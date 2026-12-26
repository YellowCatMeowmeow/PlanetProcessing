#include <QtEndian>
#include "core.h"
#include "observation.h"
#include "capture_metadata.h"
#include "output_file.h"
#ifdef _WIN32
#include "wic_input.h"
#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#else
#include "mac_raster.h"
#endif
#include <fstream>
#include <sstream>
#include <iomanip>
#include <cstring>
#include <bit>
#include <cwctype>
#include <cerrno>
namespace sms {
#ifdef _WIN32
using Microsoft::WRL::ComPtr;
static void check(HRESULT hr,const char* what){if(FAILED(hr)){std::ostringstream s;s<<what<<" (0x"<<std::hex<<uint32_t(hr)<<")";throw std::runtime_error(s.str());}}
struct ComScope{
    HRESULT hr=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
    ComScope(){
        // A Qt GUI thread already owns an STA. Keep that apartment alive until
        // this thread's WIC factory has released its last COM interface.
        if(hr==RPC_E_CHANGED_MODE)hr=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
    }
    ~ComScope(){if(SUCCEEDED(hr))CoUninitialize();}
};
// Keep decoders, encoders and their factory within a single operation. A
// thread_local factory can otherwise outlive WindowsCodecs during process exit.
struct ImageCodec {
    ComScope scope;
    ComPtr<IWICImagingFactory> factory;
    ImageCodec(){
        check(scope.hr,"COM initialization");
        check(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&factory)),"Create WIC factory");
    }
    ImageCodec(const ImageCodec&)=delete;
    ImageCodec& operator=(const ImageCodec&)=delete;
};
std::string utf8(const std::wstring& w){if(w.empty())return {};int n=WideCharToMultiByte(CP_UTF8,0,w.data(),int(w.size()),nullptr,0,nullptr,nullptr);std::string s(n,0);WideCharToMultiByte(CP_UTF8,0,w.data(),int(w.size()),s.data(),n,nullptr,nullptr);return s;}
std::wstring wide(const std::string& s){if(s.empty())return {};int n=MultiByteToWideChar(CP_UTF8,0,s.data(),int(s.size()),nullptr,0);std::wstring w(n,0);MultiByteToWideChar(CP_UTF8,0,s.data(),int(s.size()),w.data(),n);return w;}
#else
std::string utf8(const std::wstring& text) { return QString::fromStdWString(text).toUtf8().toStdString(); }
std::wstring wide(const std::string& text) { return QString::fromUtf8(text).toStdWString(); }
#endif
std::string jsonEscape(const std::string& s){std::string b;for(unsigned char c:s){if(c=='"'||c=='\\'){b+='\\';b+=c;}else if(c=='\n')b+="\\n";else if(c=='\r')b+="\\r";else if(c=='\t')b+="\\t";else if(c<32){const char* h="0123456789abcdef";b+="\\u00";b+=h[c>>4];b+=h[c&15];}else b+=c;}return b;}
uint64_t sourceFileStamp(const fs::path& p,uint64_t bytes,uint64_t previous){
    auto mix=[&](uint64_t n){previous=(previous^n)*1099511628211ull;};
    const auto normalized=fs::absolute(p).lexically_normal();
    for(wchar_t c:normalized.wstring())mix(std::towlower(c));
    mix(0);mix(bytes);mix(uint64_t(fs::last_write_time(p).time_since_epoch().count()));
    return previous;
}
Image readImage(const fs::path& path){return readImage(path,nullptr);}
Image readImage(const fs::path& path,Observation* observation){
    RasterSize original;return readImageSampled(path,observation,{},original);
}
#ifdef _WIN32
struct WicFrame {
    ComPtr<IWICBitmapFrameDecode> frame;
    UINT w,h;int channels,storageChannels;bool floating;
};
static WicFrame openWic(IWICImagingFactory* factory,const fs::path& path,std::vector<BYTE>* staging=nullptr){
    ComPtr<IWICBitmapDecoder> decoder;
    check(openWicInput(factory,path,&decoder,staging),"Open image");
    ComPtr<IWICBitmapFrameDecode> frame;check(decoder->GetFrame(0,&frame),"Read image frame");
    UINT w=0,h=0;check(frame->GetSize(&w,&h),"Image dimensions");
    WICPixelFormatGUID native;check(frame->GetPixelFormat(&native),"Image pixel format");
    const bool grayFloat=IsEqualGUID(native,GUID_WICPixelFormat32bppGrayFloat);
    const bool paddedFloat=IsEqualGUID(native,GUID_WICPixelFormat128bppRGBFloat)||IsEqualGUID(native,GUID_WICPixelFormat128bppRGBAFloat);
    const bool floating=grayFloat||IsEqualGUID(native,GUID_WICPixelFormat96bppRGBFloat)||paddedFloat;
    const bool mono=grayFloat||IsEqualGUID(native,GUID_WICPixelFormat8bppGray)||IsEqualGUID(native,GUID_WICPixelFormat16bppGray)||IsEqualGUID(native,GUID_WICPixelFormatBlackWhite);
    const int channels=mono?1:3;
    if(!w||!h||w>INT_MAX||h>INT_MAX||uint64_t(w)*h*channels>2000000000ULL)throw std::runtime_error("Invalid or excessively large image");
    return {std::move(frame),w,h,channels,paddedFloat?4:channels,floating};
}
RasterInfo inspectRaster(const fs::path& path){
    if(isFitsPath(path))return inspectFits(path);
    ImageCodec codec;
    const auto header=openWic(codec.factory.Get(),path);return {int(header.w),int(header.h),header.channels};
}
Image readImageSampled(const fs::path& path,Observation* observation,RasterSize limit,RasterSize& original){
    if(isFitsPath(path))return readFitsSampled(path,observation,limit,original);
    if(observation)*observation={};
    ImageCodec codec;
    std::vector<BYTE> staging;
    const auto [frame,w,h,channels,storageChannels,floating]=openWic(codec.factory.Get(),path,
        limit.w>0&&limit.h>0&&limit.w<=512&&limit.h<=512?&staging:nullptr);
    original={int(w),int(h)};const auto size=original.fit(limit);Image image(size.w,size.h,channels);
    const uint64_t stride64=uint64_t(w)*storageChannels*(floating?sizeof(float):sizeof(uint16_t));
    if(stride64>UINT_MAX)throw std::runtime_error("Image row exceeds WIC size limit");
    const UINT stride=UINT(stride64);
    const int block=std::min<int>(int(h),std::max(1u,(2u*1024*1024)/stride));
    const bool full=size.w==int(w)&&size.h==int(h);
    auto rectFor=[&](int y,int rows){return WICRect{0,y,int(w),rows};};
    if(floating&&full&&storageChannels==channels){
        for(int y=0;y<int(h);y+=block){
            const int count=std::min(block,int(h)-y);auto rect=rectFor(y,count);
            check(frame->CopyPixels(&rect,stride,stride*count,reinterpret_cast<BYTE*>(&image.at(0,y))),"Read float TIFF");
        }
        for(float v:image.p)if(!std::isfinite(v))throw std::runtime_error("Nonfinite image pixels are unsupported");
        return image;
    }
    std::vector<size_t> xs(size.w);
    for(int x=0;x<size.w;++x)xs[x]=size_t(int64_t(x)*w/size.w)*storageChannels;
    auto collect=[&]<class T>(IWICBitmapSource* pixels,auto convert){
        std::vector<T> buffer(size_t(block)*w*storageChannels);
        int outY=0;
        for(int y=0;y<int(h);y+=block){
            const int count=std::min(block,int(h)-y);auto rect=rectFor(y,count);
            check(pixels->CopyPixels(&rect,stride,stride*count,reinterpret_cast<BYTE*>(buffer.data())),"Read image strip");
            if constexpr(std::is_same_v<T,float>)
                for(size_t i=0;i<size_t(count)*w*storageChannels;i+=storageChannels)
                    for(int c=0;c<channels;++c)if(!std::isfinite(buffer[i+c]))throw std::runtime_error("Nonfinite image pixels are unsupported");
            for(;outY<size.h;++outY){
                const int sy=int(int64_t(outY)*h/size.h);if(sy>=y+count)break;
                const T* row=buffer.data()+size_t(sy-y)*w*storageChannels;
                float* dest=&image.at(0,outY);
                if(size.w==int(w)&&storageChannels==channels){
                    for(size_t i=0;i<size_t(w)*channels;++i)dest[i]=convert(row[i]);
                }else{
                    for(const auto sx:xs)for(int c=0;c<channels;++c)*dest++=convert(row[sx+c]);
                }
            }
        }
    };
    if(floating)collect.operator()<float>(frame.Get(),[](float v){return v;});
    else{
        ComPtr<IWICFormatConverter> converter;check(codec.factory->CreateFormatConverter(&converter),"Image converter");
        const auto format=channels==1?GUID_WICPixelFormat16bppGray:GUID_WICPixelFormat48bppRGB;
        check(converter->Initialize(frame.Get(),format,WICBitmapDitherTypeNone,nullptr,0,WICBitmapPaletteTypeCustom),"Convert image pixels");
        collect.operator()<uint16_t>(converter.Get(),[](uint16_t v){return v/65535.f;});
    }
    return image;
}
static void writeWic(const fs::path& path,const Image& im,bool png,TiffCompression compression=TiffCompression::None){
    if(im.empty())throw std::runtime_error("Cannot save empty image");if(!path.parent_path().empty())fs::create_directories(path.parent_path());
    ImageCodec codec;
    auto* factory=codec.factory.Get();
    // CREATE_NEW: never silently replace a prior stack, reference or external file.
    HANDLE guard=CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(guard==INVALID_HANDLE_VALUE)throw std::runtime_error("Output exists or cannot create: "+utf8(path.wstring()));CloseHandle(guard);
    try{
        ComPtr<IWICStream> stream;check(factory->CreateStream(&stream),"Create image stream");check(stream->InitializeFromFilename(path.c_str(),GENERIC_WRITE),"Open output stream");
        ComPtr<IWICBitmapEncoder> encoder;check(factory->CreateEncoder(png?GUID_ContainerFormatPng:GUID_ContainerFormatTiff,nullptr,&encoder),"Create encoder");check(encoder->Initialize(stream.Get(),WICBitmapEncoderNoCache),"Initialize encoder");
        ComPtr<IWICBitmapFrameEncode> frame;ComPtr<IPropertyBag2> props;check(encoder->CreateNewFrame(&frame,&props),"Create output frame");
        if(!png){PROPBAG2 option{};option.pstrName=const_cast<wchar_t*>(L"TiffCompressionMethod");VARIANT v;VariantInit(&v);v.vt=VT_UI1;v.bVal=compression==TiffCompression::Lzw?WICTiffCompressionLZW:compression==TiffCompression::Zip?WICTiffCompressionZIP:WICTiffCompressionNone;check(props->Write(1,&option,&v),"Set TIFF compression");}
        check(frame->Initialize(props.Get()),"Initialize frame");check(frame->SetSize(im.w,im.h),"Set size");WICPixelFormatGUID fmt=im.c==1?GUID_WICPixelFormat16bppGray:GUID_WICPixelFormat48bppRGB;auto requested=fmt;check(frame->SetPixelFormat(&fmt),"Set 16-bit format");
        if(!IsEqualGUID(requested,fmt))throw std::runtime_error("Encoder does not support requested 16-bit format");
        const size_t stride=size_t(im.w)*im.c;
        const int block=std::min(im.h,std::max(1,int(524288/stride)));
        std::vector<uint16_t> bytes(stride*block);
        for(int y=0;y<im.h;y+=block){
            const int rows=std::min(block,im.h-y);const float* src=im.p.data()+stride*y;
            for(size_t i=0;i<stride*rows;++i)bytes[i]=uint16_t(std::round(std::clamp(src[i],0.f,1.f)*65535));
            check(frame->WritePixels(rows,UINT(stride*2),UINT(stride*rows*2),reinterpret_cast<BYTE*>(bytes.data())),"Write pixels");
        }
        check(frame->Commit(),"Commit frame");check(encoder->Commit(),"Commit image");
    }catch(...){DeleteFileW(path.c_str());throw;}
}
void writeTiff(const fs::path& p,const Image& a,TiffCompression compression){writeWic(p,a,false,compression);}
void writePng(const fs::path& p,const Image& a){writeWic(p,a,true);}
#else
RasterInfo inspectRaster(const fs::path& path) {
    if (isFitsPath(path))
        return inspectFits(path);
    const auto [width, height, channels] = pp::RasterReader(path).geometry();
    return {width, height, channels};
}

Image readImageSampled(const fs::path& path, Observation* observation, RasterSize limit, RasterSize& original) {
    if (isFitsPath(path))
        return readFitsSampled(path, observation, limit, original);
    if (observation)
        *observation = {};
    pp::RasterReader reader(path);
    const auto [width, height, channels] = reader.geometry();
    original = {width, height};
    const auto size = original.fit(limit);
    Image image;
    image.w = size.w;
    image.h = size.h;
    image.c = channels;
    image.p = reader.read(size.w, size.h);
    return image;
}

static void writeNativeRaster(const fs::path& path, const Image& image, pp::RasterEncoding format,
                              pp::RasterCompression compression) {
    if (image.empty())
        throw std::runtime_error("Cannot save empty image");
    if (!path.parent_path().empty())
        fs::create_directories(path.parent_path());
    pp::writeRaster(path, {image.w, image.h, image.c}, format, compression, true,
        [&](int y, std::span<uint16_t> pixels) {
            const auto* source = image.p.data() + size_t(y) * pixels.size();
            for (size_t x = 0; x < pixels.size(); ++x)
                pixels[x] = uint16_t(std::lround(std::clamp(source[x], 0.f, 1.f) * 65535.f));
        });
}

void writeTiff(const fs::path& path, const Image& image, TiffCompression compression) {
    const auto method = compression == TiffCompression::Lzw ? pp::RasterCompression::Lzw :
        compression == TiffCompression::Zip ? pp::RasterCompression::Zip : pp::RasterCompression::None;
    writeNativeRaster(path, image, pp::RasterEncoding::Tiff16, method);
}

void writePng(const fs::path& path, const Image& image) {
    writeNativeRaster(path, image, pp::RasterEncoding::Png16, pp::RasterCompression::None);
}
#endif
void writeFits(const fs::path& path,const Image& im){
    writeFits(path,im,Observation{});
}
void writeFits(const fs::path& path,const Image& im,const std::string& observationUtc){
    std::map<std::string,std::string> values{{"DATE-AVG","'"+observationUtc+"'"}};
    const auto time=observationFromCards(values,{});
    writeFits(path,im,referenceObservation({},time.ticks,"UTC"));
}
void writeFits(const fs::path& path,const Image& im,const Observation& observation){
    writeFitsRows(path,im.w,im.h,im.c,observation,[&](int c,int y,float* line){
        for(int x=0;x<im.w;++x)line[x]=im.at(x,y,c);
    });
}
void writeFitsRows(const fs::path& path,int w,int h,int channels,const Observation& observation,
                   const std::function<void(int,int,float*)>& fill){
    if(w<=0||h<=0||(channels!=1&&channels!=3))throw std::runtime_error("Invalid FITS dimensions");
    if(fs::exists(path))throw std::runtime_error("FITS output already exists");
    std::ofstream f(path,std::ios::binary);
    if(!f)throw std::runtime_error("无法创建 FITS 文件，请检查输出目录是否可写："+utf8(path.wstring()));
    auto checkWrite=[&]{
        if(f)return;
        const auto failure=errno;
        if(f.is_open())f.close();
        std::error_code ignored;
        fs::remove(path,ignored);
        const auto space=fs::space(path.parent_path().empty()?fs::path(L"."):path.parent_path(),ignored);
        if(failure==ENOSPC||(!ignored&&space.available==0))throw std::runtime_error("磁盘空间不足，无法写完 FITS 文件："+utf8(path.wstring()));
        throw std::runtime_error("无法写完 FITS 文件，请检查磁盘和输出目录："+utf8(path.wstring()));
    };
    std::string header;auto card=[&](std::string key,std::string value){key.resize(8,' ');std::string s=key+"= "+value;s.resize(80,' ');header+=s;};
    card("SIMPLE","                   T");card("BITPIX","                 -32");card("NAXIS",channels==1?"                   2":"                   3");
    card("NAXIS1",std::string(20-std::to_string(w).size(),' ')+std::to_string(w));card("NAXIS2",std::string(20-std::to_string(h).size(),' ')+std::to_string(h));if(channels==3)card("NAXIS3","                   3");
    for(const auto& item:observation.cards)header+=item;
    std::string end="END";end.resize(80,' ');header+=end;header.resize(((header.size()+2879)/2880)*2880,' ');f.write(header.data(),header.size());checkWrite();
    std::vector<float> line(w);
    const int rows=std::min(h,std::max(1,262144/w));
    std::vector<uint32_t> block(size_t(w)*rows);
    size_t used=0;
    for(int c=0;c<channels;++c)for(int y=h-1;y>=0;--y){
        fill(c,y,line.data());
        for(int x=0;x<w;++x)block[used+x]=qToBigEndian(std::bit_cast<uint32_t>(line[x]));
        used+=w;
        if(used==block.size()||y==0){
            f.write(reinterpret_cast<const char*>(block.data()),std::streamsize(used*4));
            checkWrite();used=0;
        }
    }
    size_t bytes=size_t(w)*h*channels*4,pad=(2880-bytes%2880)%2880;std::string zeros(pad,'\0');f.write(zeros.data(),zeros.size());
    f.close();checkWrite();
}
static fs::path reportStagingPath(fs::path path) {
    static std::atomic<uint64_t> serial = 0;
    path += "." + std::to_string(QCoreApplication::applicationPid()) + "." + std::to_string(++serial) + ".tmp";
    return path;
}

static void writeRanking(const fs::path& report,const Analysis& a,const SerInfo& s){
    auto dest=report;dest.replace_extension(".pprank");
    if(fs::exists(dest))throw std::runtime_error("Quality ranking already exists");
    const auto temp=reportStagingPath(dest);
    struct Cleanup{fs::path p;~Cleanup(){std::error_code ec;fs::remove(p,ec);}} cleanup{temp};
    std::ofstream file(temp,std::ios::binary);
    const auto valid=std::count_if(a.frames.begin(),a.frames.end(),[](const auto& f){return f.valid&&std::isfinite(f.quality);});
    file<<"PP-RANK-1\n{\"source\":\""<<jsonEscape(utf8(s.source.wstring()))<<"\",\"source_frames\":"<<s.frames
        <<",\"width\":"<<s.w<<",\"height\":"<<s.h<<",\"source_stamp\":\""<<s.sourceStamp
        <<"\",\"evaluated\":"<<a.frames.size()<<",\"valid\":"<<valid<<"}\n";
    std::vector<uint32_t> block;block.reserve(8192);
    for(const auto& f:a.frames)if(f.valid&&std::isfinite(f.quality)){
        block.push_back(f.index);block.push_back(std::bit_cast<uint32_t>(float(f.quality)));
        if(block.size()==block.capacity()){file.write(reinterpret_cast<const char*>(block.data()),std::streamsize(block.size()*4));block.clear();}
    }
    if(!block.empty())file.write(reinterpret_cast<const char*>(block.data()),std::streamsize(block.size()*4));
    file.close();if(!file||!commitNewFile(temp,dest))throw std::runtime_error("Cannot finish quality ranking");
}
void writeAnalysis(const fs::path& path,const Analysis& a,const Options& o,const SerInfo& s){
    auto side=path;side.replace_extension(".pprank");
    if(fs::exists(path)||fs::exists(side))throw std::runtime_error("Analysis output already exists; choose a new output folder");
    const auto temp=reportStagingPath(path);
    struct Cleanup{fs::path path;~Cleanup(){std::error_code ec;fs::remove(path,ec);}} cleanup{temp};
    std::ofstream f(temp);if(!f)throw std::runtime_error("Cannot write analysis report");
    f<<std::setprecision(9)<<"{\n\"version\":\""<<version<<"\",\"source\":\""<<jsonEscape(utf8(s.source.wstring()))<<"\",\"width\":"<<s.w<<",\"height\":"<<s.h<<",\"bits\":"<<s.bits<<",\"color\":"<<s.color<<",\"source_frames\":"<<s.frames<<",\"analysis_seconds\":"<<a.seconds<<",\n";
    f<<"\"source_stamp\":\""<<s.sourceStamp<<"\",\n";
    f<<"\"prestack_filter\":{\"chroma_sigma_input_pixels\":"<<o.chromaPrefilter<<",\"cubic_supersampling\":"<<(o.cubicSupersampling?"true":"false")<<"},\n";
    f<<"\"capture_metadata\":"<<captureMetadataJson(readCaptureMetadata(s.source))<<",\n";
    auto boolean=[](bool value){return value?"true":"false";};
    f<<"\"as4_workflow\":{\"quality_estimator\":\""<<(o.qualityEstimator==QualityEstimator::Laplacian?"laplacian":"gradient")
      <<"\",\"noise_used\":"<<a.effectiveNoise<<",\"reference_frames_used\":"<<a.referenceFramesUsed
      <<",\"reference_center_percent\":"<<o.referenceCenterPercent<<",\"retention_percent\":"<<o.keepBestPercent
      <<",\"transparency_recovery\":"<<boolean(o.transparencyRecovery)<<",\"sigma_clip\":"<<o.sigmaClip
      <<",\"ultra_smooth\":"<<boolean(o.ultraSmooth)<<",\"tracking_buffer\":"<<boolean(o.trackingBuffer)
      <<",\"background_adu8\":"<<o.backgroundValue
      <<",\"sharpen_filter\":\""<<jsonEscape(utf8(o.sharpenFilter.wstring()))<<"\""
      <<",\"effective_anchor\":["<<a.anchor.x<<","<<a.anchor.y<<","<<a.anchor.w<<","<<a.anchor.h
      <<"],\"raw_cfa_drizzle\":"<<boolean(o.rawCfaDrizzle)<<",\"exhaustive_search\":"<<boolean(o.exhaustiveSearch)
      <<",\"defect_map\":\""<<jsonEscape(utf8(o.defectMap.wstring()))<<"\",\"row_noise\":"<<boolean(o.rowNoise)
      <<",\"column_noise\":"<<boolean(o.columnNoise)<<",\"blur_x\":"<<o.blurHorizontal<<",\"blur_y\":"<<o.blurVertical
      <<",\"observer_rotation\":"<<boolean(o.observerRotation.has_value())<<"},\n";
    f<<"\"geometry\":{\"format\":\""<<jsonEscape(s.format)<<"\",\"reference_index\":"<<a.referenceIndex<<",\"reference_passes\":"<<a.referencePasses<<",\"bootstrap_frames\":"<<a.bootstrapFrames<<",\"auto_rotation\":"<<(o.autoRotation?"true":"false")<<",\"rotation_rate_degrees_per_minute\":"<<o.rotationRate<<",\"fps\":"<<o.fps<<",\"max_rotation\":"<<o.maxRotation<<",\"expand\":"<<(o.expand?"true":"false")<<",\"double_reference\":"<<(o.doubleReference?"true":"false")<<",\"anchor\":["<<o.anchor.x<<","<<o.anchor.y<<","<<o.anchor.w<<","<<o.anchor.h<<"],\"excluded\":[";for(size_t i=0;i<o.excluded.size();++i){if(i)f<<",";f<<o.excluded[i];}f<<"]},\n";
    f<<"\"processing\":{\"first\":"<<o.first<<",\"last\":"<<o.last<<",\"step\":"<<o.step<<",\"max_frames\":"<<o.maxFrames<<",\"threads\":"<<o.threads<<",\"search_radius\":"<<o.searchRadius<<",\"reference_frames\":"<<o.referenceFrames<<",\"ap_min_brightness\":"<<o.apMinBrightness<<",\"ap_min_contrast\":"<<o.apMinContrast
     <<",\"ap_min_center_brightness\":"<<o.apMinCenterBrightness<<",\"local\":"<<(o.local?"true":"false")<<",\"multiscale\":"<<(o.multiScale?"true":"false")<<",\"color_override\":"<<o.colorOverride<<",\"invert_endian\":"<<(o.invertEndian?"true":"false")<<",\"normalize_to\":"<<o.normalizeTo<<",\"rgb_align\":"<<(o.rgbAlign?"true":"false")<<",\"crop_valid\":"<<(o.cropValid?"true":"false")<<",\"sharpen_amount\":"<<o.sharpenAmount<<",\"dark\":\""<<jsonEscape(utf8(o.dark.wstring()))<<"\",\"flat\":\""<<jsonEscape(utf8(o.flat.wstring()))<<"\",\"percentages\":[";for(size_t i=0;i<o.percentages.size();++i){if(i)f<<",";f<<o.percentages[i];}f<<"],\"counts\":[";for(size_t i=0;i<o.counts.size();++i){if(i)f<<",";f<<o.counts[i];}f<<"]},\n";
    f<<"\"options\":{\"method\":\""<<(o.method==Options::Method::Lucky?"lucky":o.method==Options::Method::Fourier?"fourier-burst-experimental":"knox-thompson-experimental")<<"\",\"target\":\""<<(o.target==Options::Target::Planet?"planet":"surface")<<"\",\"noise_robust\":"<<o.noiseRobust<<",\"ap_size\":"<<o.apSize<<",\"local_quality\":"<<(o.localQuality?"true":"false")<<",\"subpixel_fit\":\""<<(o.coupledSubpixel?"coupled":"axis")<<"\",\"resampling\":\""<<(o.resampling==Resampling::Cubic?"cubic_limited":"linear")<<"\",\"drizzle\":"<<o.drizzle<<",\"pixfrac\":"<<o.pixfrac<<",\"speckle_strength\":"<<o.speckleStrength<<",\"speckle_cutoff\":"<<o.speckleCutoff<<",\"speckle_max_gain\":"<<o.speckleMaxGain<<",\"fourier_power\":"<<o.fourierPower<<",\"fourier_strength\":"<<o.fourierStrength<<",\"roi\":["<<o.roi.x<<","<<o.roi.y<<","<<o.roi.w<<","<<o.roi.h<<"]},\n\"alignment_points\":[";
    for(size_t i=0;i<a.aps.size();++i){auto p=a.aps[i];if(i)f<<",";f<<"["<<p.x<<","<<p.y<<","<<p.size<<"]";}f<<"],\n\"frames\":[\n";
    for(size_t i=0;i<a.frames.size();++i){auto r=a.frames[i];if(i)f<<",\n";f<<"{\"index\":"<<r.index<<",\"quality\":"<<r.quality<<",\"dx\":"<<r.shift.x<<",\"dy\":"<<r.shift.y<<",\"confidence\":"<<r.shift.confidence<<",\"rotation_degrees\":"<<r.angle<<",\"valid\":"<<(r.valid?"true":"false")<<"}";}f<<"\n],\"tracking_cache\":{\"frames\":"<<a.trackingCache.size()<<",\"bytes\":"<<a.trackingCacheBytes<<",\"limit_bytes\":268435456}}\n";
    f.close();if(!f)throw std::runtime_error("Cannot finish analysis report");
    if(!commitNewFile(temp,path))throw std::runtime_error("Cannot commit analysis report");
    try{writeRanking(path,a,s);}
    catch(...){std::error_code ec;fs::remove(path,ec);throw;}
}
void writeStackReport(const fs::path& path,const StackResult& r){
    if(fs::exists(path))throw std::runtime_error("Stack report already exists");std::ofstream f(path);if(!f)throw std::runtime_error("Cannot write stack report");
    f<<"{\"version\":\""<<version<<"\",\"accumulation_precision\":\"float64_numerator_and_weight\",\"frames\":"<<r.used<<",\"stack_seconds\":"<<r.seconds<<",\"width\":"<<r.image.w<<",\"height\":"<<r.image.h<<",\"channels\":"<<r.image.c
     <<",\"canvas_origin\":["<<r.originX<<","<<r.originY<<"],\"speckle_frames\":"<<r.speckleFrames<<",\"speckle_status\":\""<<r.speckleStatus<<"\",\"fourier_frames\":"<<r.fourierFrames<<",\"fourier_status\":\""<<r.fourierStatus<<"\",\"uncovered_pixels_filled_from_reference\":"<<r.uncoveredPixels
     <<",\"uncovered_pixels_total\":"<<r.uncoveredTotal<<",\"cfa_uncovered_channel_samples\":"<<r.cfaUncoveredSamples
     <<",\"sigma_applied\":"<<(r.sigmaApplied?"true":"false")<<",\"sigma_rejected_samples\":"<<r.sigmaRejectedSamples
     <<",\"evaluated_frames\":"<<r.evaluatedFrames<<",\"alignment_points\":"<<r.alignmentPoints
     <<",\"contributing_frames\":"<<r.contributingFrames<<",\"contributing_utc_count\":"<<r.timedFrames
     <<",\"requested_percent\":"<<r.requestedPercent<<",\"time_basis\":\""<<jsonEscape(r.observation.basis)<<"\""
     <<",\"utc_midpoint\":\""<<utcString(r.observation.ticks)<<"\"";
    f<<",\"sampling_reference\":\""<<jsonEscape(utf8(r.samplingReference.wstring()))<<"\",\"output_pixels_per_input_pixel\":"<<r.outputPixelsPerInputPixel;
    f<<",\"sampling_source\":\""<<jsonEscape(utf8(r.samplingSource.wstring()))<<"\",\"sampling_frame\":"<<r.samplingFrame
     <<",\"sampling_width\":"<<r.samplingWidth<<",\"sampling_height\":"<<r.samplingHeight;
    f<<",\"ap_boxes\":[";
    for(size_t i=0;i<r.usedPoints.size();++i){const auto& p=r.usedPoints[i];if(i)f<<",";f<<"["<<p.x<<","<<p.y<<","<<p.size<<"]";}
    f<<"]";
    if(const auto& d=r.drizzleProfile)
        f<<",\"drizzle\":{\"method\":\"astrodrizzle-studio\",\"kernel\":\""<<(d->gaussian?"gaussian":"square")
         <<"\",\"parameter\":"<<d->parameter<<",\"raw_bayer\":"<<(r.drizzleBayer?"true":"false")
         <<",\"bayer_recentered\":"<<(r.bayerRecentered?"true":"false")
         <<",\"phase_weight_cv\":"<<d->weightCv<<",\"phase_min_relative_weight\":"<<d->minimumRelativeWeight<<"}";
    if(const auto& alignment=r.cfaAlignment){
        f<<",\"cfa_rgb_alignment\":{\"coordinates\":\"ROI-centered input pixels\"";
        for(int ch:{0,2}){
            const auto& a=(*alignment)[ch];
            f<<",\""<<(ch==0?"R":"B")<<"\":{\"offset_x\":"<<a.shift.x<<",\"offset_y\":"<<a.shift.y
             <<",\"scale_relative_to_green\":"<<a.scale<<"}";
        }
        f<<"}";
    }
    f<<",\"tracking_cache_hits\":"<<r.trackingCacheHits<<",\"tracking_cache_misses\":"<<r.trackingCacheMisses<<",\"timing\":{\"read_seconds\":"<<r.readSeconds<<",\"local_match_seconds\":"<<r.matchSeconds<<",\"accumulation_seconds\":"<<r.accumulationSeconds<<",\"speckle_seconds\":"<<r.speckleSeconds<<",\"fourier_seconds\":"<<r.fourierSeconds<<"}}\n";
}
}

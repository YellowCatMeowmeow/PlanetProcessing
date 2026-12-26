#include <QtEndian>
#include "solar.hpp"
#include "parallel.h"
#ifdef _WIN32
#include "wic_input.h"
#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#else
#include "mac_raster.h"
#include <QString>
#endif
#include <fstream>
#include <cstring>
#include <bit>
#include <sstream>

namespace solar {
#ifdef _WIN32
using Microsoft::WRL::ComPtr;
static void hr(HRESULT value,const char* operation){
    if(FAILED(value)){std::ostringstream s;s<<operation<<" (HRESULT 0x"<<std::hex<<unsigned(value)<<")";throw std::runtime_error(s.str());}
}
struct Codec {
    ComPtr<IWICImagingFactory> factory;
    bool owns=false;
    Codec(){HRESULT r=CoInitializeEx(nullptr,COINIT_MULTITHREADED);owns=SUCCEEDED(r);
        if(FAILED(r)&&r!=RPC_E_CHANGED_MODE)hr(r,"COM initialization");
        hr(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&factory)),"WIC initialization");}
    ~Codec(){factory.Reset();if(owns)CoUninitialize();}
};
static IWICImagingFactory* codec(){thread_local Codec value;return value.factory.Get();}
#endif
void checkCancel(const std::atomic_bool* c){if(c&&c->load())throw Cancelled();}
#ifdef _WIN32
std::string utf8(const std::wstring& s){
    if(s.empty())return {};int n=WideCharToMultiByte(CP_UTF8,0,s.data(),int(s.size()),nullptr,0,nullptr,nullptr);
    std::string out(n,0);WideCharToMultiByte(CP_UTF8,0,s.data(),int(s.size()),out.data(),n,nullptr,nullptr);return out;
}
std::wstring wide(const std::string& s){
    if(s.empty())return {};int n=MultiByteToWideChar(CP_UTF8,0,s.data(),int(s.size()),nullptr,0);
    std::wstring out(n,0);MultiByteToWideChar(CP_UTF8,0,s.data(),int(s.size()),out.data(),n);return out;
}
#else
std::string utf8(const std::wstring& text) { return QString::fromStdWString(text).toUtf8().toStdString(); }
std::wstring wide(const std::string& text) { return QString::fromUtf8(text).toStdWString(); }
#endif
std::string jsonString(const std::string& s){
    std::string o="\"";const char* hex="0123456789abcdef";
    for(unsigned char c:s){if(c=='"'||c=='\\'){o+='\\';o+=char(c);}else if(c<32){o+="\\u00";o+=hex[c>>4];o+=hex[c&15];}else o+=char(c);}return o+'"';
}
static void dimensions(int w,int h){
    if(w<1||h<1||w>50000||h>50000||uint64_t(w)*h>250000000)throw std::runtime_error("Image dimensions exceed safety limits");
}
static Image readFits(const fs::path& path){
    std::ifstream file(path,std::ios::binary);if(!file)throw std::runtime_error("Cannot open FITS");
    int bitpix=0,naxis=0,w=0,h=0,planes=1;double scale=1,zero=0;size_t cards=0;bool ended=false,topDown=false;
    std::string card(80,' ');
    while(cards<100000&&file.read(card.data(),80)){++cards;std::string key=card.substr(0,8);key.erase(key.find_last_not_of(' ')+1);
        if(key=="END"){ended=true;break;}if(card[8]!='=')continue;
        std::string value=card.substr(10);
        if(key=="ROWORDER"){topDown=value.find("TOP-DOWN")!=std::string::npos;continue;}
        for(char& c:value)if(c=='D')c='E';
        if(key=="BITPIX")bitpix=std::stoi(value);else if(key=="NAXIS")naxis=std::stoi(value);else if(key=="NAXIS1")w=std::stoi(value);else if(key=="NAXIS2")h=std::stoi(value);else if(key=="NAXIS3")planes=std::stoi(value);else if(key=="BSCALE")scale=std::stod(value);else if(key=="BZERO")zero=std::stod(value);
    }
    if(!ended||(naxis!=2&&!(naxis==3&&planes==3)))throw std::runtime_error("FITS requires a 2D primary HDU or a 3-plane RGB primary HDU");
    if(naxis==2)planes=1;
    dimensions(w,h);if(bitpix!=8&&bitpix!=16&&bitpix!=32&&bitpix!=-32&&bitpix!=-64)throw std::runtime_error("Unsupported FITS BITPIX");
    file.seekg(std::streamoff(((cards*80+2879)/2880)*2880));Image out(w,h);if(planes==3)out.rgb.resize(out.p.size()*3);const int bytes=std::abs(bitpix)/8;
    // Linear intermediate files are unscaled, big-endian float planes. Use
    // bounded blocks here so each frame needs only a handful of stream reads.
    if(bitpix==-32&&scale==1&&zero==0){
        const int rows=std::min(h,std::max(1,262144/w));
        std::vector<uint32_t> block(size_t(rows)*w);
        for(int c=0;c<planes;++c)for(int start=0;start<h;start+=rows){
            const int count=std::min(h-start,rows);
            if(!file.read(reinterpret_cast<char*>(block.data()),std::streamsize(count)*w*4))
                throw std::runtime_error("Truncated FITS data");
            for(int y=0;y<count;++y){
                const int dst=topDown?start+y:h-1-start-y;
                const auto* values=block.data()+size_t(y)*w;
                auto* pixels=(planes==1?out.p:out.rgb).data()+size_t(dst)*w*planes+c;
                for(int x=0;x<w;++x){
                    const float v=std::bit_cast<float>(uint32_t(qFromBigEndian(values[x])));
                    pixels[x*planes]=std::isfinite(v)&&v!=0.f?v:0.f;
                }
            }
        }
        out.updateLuminance();
        return out;
    }
    std::vector<unsigned char> row(size_t(w)*bytes);
    for(int channel=0;channel<planes;++channel)for(int y=0;y<h;++y){if(!file.read(reinterpret_cast<char*>(row.data()),std::streamsize(row.size())))throw std::runtime_error("Truncated FITS data");
        for(int x=0;x<w;++x){uint64_t v=0;for(int b=0;b<bytes;++b)v=(v<<8)|row[size_t(x)*bytes+b];double n=0;
            switch(bitpix){case 8:n=double(v);break;case 16:n=double(int16_t(v));break;case 32:n=double(int32_t(v));break;case -32:{uint32_t u=uint32_t(v);n=std::bit_cast<float>(u);break;}case -64:n=std::bit_cast<double>(v);break;}
            n=n*scale+zero;if(bitpix==8)n/=255.;else if(bitpix==16)n/=65535.;
            float pixel=std::isfinite(n)?float(n):0;
            const int rowY=topDown?y:h-1-y;
            if(planes==3)out.rgb[(size_t(rowY)*w+x)*3+channel]=pixel;else out.at(x,rowY)=pixel;
        }}out.updateLuminance();return out;
}
Image readImage(const fs::path& path){
    std::wstring extension=path.extension().wstring();std::transform(extension.begin(),extension.end(),extension.begin(),towlower);
    if(extension==L".fits"||extension==L".fit"||extension==L".fts")return readFits(path);
#ifdef _WIN32
    std::vector<BYTE> staging;
    ComPtr<IWICBitmapDecoder> decoder;hr(sms::openWicInput(codec(),path,&decoder,&staging),"Decode image");
    ComPtr<IWICBitmapFrameDecode> frame;hr(decoder->GetFrame(0,&frame),"Read image frame");
    UINT w,h;hr(frame->GetSize(&w,&h),"Read image size");dimensions(int(w),int(h));
    WICPixelFormatGUID format;hr(frame->GetPixelFormat(&format),"Read pixel format");Image out{int(w),int(h)};
    if(IsEqualGUID(format,GUID_WICPixelFormat32bppGrayFloat)){
        hr(frame->CopyPixels(nullptr,w*4,UINT(out.p.size()*4),reinterpret_cast<BYTE*>(out.p.data())),"Read float image");
        for(float& v:out.p)if(!std::isfinite(v))v=0;
    }else if(IsEqualGUID(format,GUID_WICPixelFormat16bppGray)||IsEqualGUID(format,GUID_WICPixelFormat8bppGray)){
        if(IsEqualGUID(format,GUID_WICPixelFormat16bppGray)){
            std::vector<uint16_t> raw(out.p.size());hr(frame->CopyPixels(nullptr,w*2,UINT(raw.size()*2),reinterpret_cast<BYTE*>(raw.data())),"Read 16-bit grayscale");
            parallelFor(size_t(0),raw.size(),[&](size_t i){out.p[i]=raw[i]/65535.f;});
        }else{std::vector<BYTE> raw(out.p.size());hr(frame->CopyPixels(nullptr,w,UINT(raw.size()),raw.data()),"Read 8-bit grayscale");for(size_t i=0;i<raw.size();++i)out.p[i]=raw[i]/255.f;}
    }else{
        // Keep source colour and an independent luminance plane for registration.
        ComPtr<IWICFormatConverter> converter;hr(codec()->CreateFormatConverter(&converter),"Create pixel converter");
        hr(converter->Initialize(frame.Get(),GUID_WICPixelFormat48bppRGB,WICBitmapDitherTypeNone,nullptr,0,WICBitmapPaletteTypeCustom),"Convert RGB pixels");
        std::vector<uint16_t> raw(size_t(w)*h*3);hr(converter->CopyPixels(nullptr,w*6,UINT(raw.size()*2),reinterpret_cast<BYTE*>(raw.data())),"Read RGB image");
        out.rgb.resize(raw.size());parallelFor(size_t(0),raw.size(),[&](size_t i){out.rgb[i]=raw[i]/65535.f;});out.updateLuminance();
    }return out;
#else
    pp::RasterReader reader(path);
    const auto [width, height, channels] = reader.geometry();
    dimensions(width, height);
    Image result(width, height);
    auto pixels = reader.read(width, height, false);
    if (channels == 1) {
        result.p = std::move(pixels);
    } else {
        result.rgb = std::move(pixels);
        result.updateLuminance();
    }
    return result;
#endif
}
#ifdef _WIN32
static void encode(const fs::path& path,int w,int h,const BYTE* pixels,UINT stride,WICPixelFormatGUID desired,bool tiff){
    ComPtr<IWICStream> stream;hr(codec()->CreateStream(&stream),"Create output stream");hr(stream->InitializeFromFilename(path.c_str(),GENERIC_WRITE),"Open output file");
    ComPtr<IWICBitmapEncoder> encoder;hr(codec()->CreateEncoder(tiff?GUID_ContainerFormatTiff:GUID_ContainerFormatPng,nullptr,&encoder),"Create encoder");
    hr(encoder->Initialize(stream.Get(),WICBitmapEncoderNoCache),"Initialize encoder");
    ComPtr<IWICBitmapFrameEncode> frame;ComPtr<IPropertyBag2> props;hr(encoder->CreateNewFrame(&frame,&props),"Create output frame");
    if(tiff){PROPBAG2 option{};option.pstrName=const_cast<wchar_t*>(L"TiffCompressionMethod");VARIANT v;VariantInit(&v);v.vt=VT_UI1;v.bVal=WICTiffCompressionNone;hr(props->Write(1,&option,&v),"Set TIFF compression");}
    hr(frame->Initialize(props.Get()),"Initialize frame");hr(frame->SetSize(w,h),"Set output size");auto actual=desired;
    hr(frame->SetPixelFormat(&actual),"Set output depth");if(!IsEqualGUID(actual,desired))throw std::runtime_error("Encoder cannot preserve requested pixel depth");
    hr(frame->WritePixels(h,stride,stride*h,const_cast<BYTE*>(pixels)),"Encode pixels");hr(frame->Commit(),"Commit frame");hr(encoder->Commit(),"Commit image");
}
void writeRGB(const fs::path& path,const RGB& rgb,bool tiff16){
    if(tiff16)encode(path,rgb.w,rgb.h,reinterpret_cast<const BYTE*>(rgb.p.data()),UINT(rgb.w*6),GUID_WICPixelFormat48bppRGB,true);
    else{std::vector<BYTE> raw(rgb.p.size());for(size_t i=0;i<raw.size();i+=3){raw[i]=BYTE((unsigned(rgb.p[i+2])+128)/257);raw[i+1]=BYTE((unsigned(rgb.p[i+1])+128)/257);raw[i+2]=BYTE((unsigned(rgb.p[i])+128)/257);}encode(path,rgb.w,rgb.h,raw.data(),rgb.w*3,GUID_WICPixelFormat24bppBGR,false);}
}
void writeGray16(const fs::path& path,const Image& image){
    std::vector<uint16_t> raw(image.p.size());for(size_t i=0;i<raw.size();++i)raw[i]=uint16_t(std::clamp(image.p[i],0.f,1.f)*65535.f+.5f);
    encode(path,image.w,image.h,reinterpret_cast<BYTE*>(raw.data()),image.w*2,GUID_WICPixelFormat16bppGray,true);
}
#else
void writeRGB(const fs::path& path, const RGB& rgb, bool tiff16) {
    pp::writeRaster(path, {rgb.w, rgb.h, 3}, tiff16 ? pp::RasterEncoding::Tiff16 : pp::RasterEncoding::Png8,
                    pp::RasterCompression::None, false, [&](int y, std::span<uint16_t> row) {
        std::copy_n(rgb.p.data() + size_t(y) * row.size(), row.size(), row.data());
    });
}

void writeGray16(const fs::path& path, const Image& image) {
    pp::writeRaster(path, {image.w, image.h, 1}, pp::RasterEncoding::Tiff16, pp::RasterCompression::None, false,
                    [&](int y, std::span<uint16_t> row) {
        const auto* source = image.p.data() + size_t(y) * row.size();
        for (size_t x = 0; x < row.size(); ++x)
            row[x] = uint16_t(std::lround(std::clamp(source[x], 0.f, 1.f) * 65535.f));
    });
}
#endif
float sample(const Image& in,double x,double y){
    if(x<0||y<0||x>in.w-1||y>in.h-1)return 0;
    int ix=int(x),iy=int(y),jx=std::min(ix+1,in.w-1),jy=std::min(iy+1,in.h-1);float dx=float(x-ix),dy=float(y-iy);
    return (in.at(ix,iy)*(1-dx)+in.at(jx,iy)*dx)*(1-dy)+(in.at(ix,jy)*(1-dx)+in.at(jx,jy)*dx)*dy;
}
static float sampleColor(const Image& in,double x,double y,int c){
    if(x<0||y<0||x>in.w-1||y>in.h-1)return 0;
    int ix=int(x),iy=int(y),jx=std::min(ix+1,in.w-1),jy=std::min(iy+1,in.h-1);float dx=float(x-ix),dy=float(y-iy);
    auto get=[&](int xx,int yy){return in.rgb[(size_t(yy)*in.w+xx)*3+c];};
    return (get(ix,iy)*(1-dx)+get(jx,iy)*dx)*(1-dy)+(get(ix,jy)*(1-dx)+get(jx,jy)*dx)*dy;
}
Image resize(const Image& in,int w,int h){
    if(in.w==w&&in.h==h)return in;Image out(w,h);
    if(in.color())out.rgb.resize(out.p.size()*3);
    parallelFor(0,h,[&](int y){for(int x=0;x<w;++x){double sx=std::clamp((x+.5)*in.w/w-.5,0.,double(in.w-1)),sy=std::clamp((y+.5)*in.h/h-.5,0.,double(in.h-1));out.at(x,y)=sample(in,sx,sy);
        if(in.color())for(int c=0;c<3;++c)out.rgb[(size_t(y)*w+x)*3+c]=sampleColor(in,sx,sy,c);
    }});return out;
}
Image thumbnail(const Image& in,int maximum){double s=std::min(1.,double(maximum)/std::max(in.w,in.h));return resize(in,std::max(1,int(std::round(in.w*s))),std::max(1,int(std::round(in.h*s))));}
Image warp(const Image& in,int w,int h,const Transform& t){
    double det=t.a*t.d-t.b*t.c;if(std::abs(det)<1e-12)throw std::runtime_error("Invalid alignment transform");Image out(w,h);
    if(in.color())out.rgb.resize(out.p.size()*3);
    parallelFor(0,h,[&](int y){for(int x=0;x<w;++x){double px=x-t.tx,py=y-t.ty,sx=(t.d*px-t.b*py)/det,sy=(-t.c*px+t.a*py)/det;out.at(x,y)=sample(in,sx,sy);
        if(in.color())for(int c=0;c<3;++c)out.rgb[(size_t(y)*w+x)*3+c]=sampleColor(in,sx,sy,c);
    }});return out;
}
std::vector<uint32_t> bgra(const RGB& rgb,int maximum){
    double s=std::min(1.,double(maximum)/std::max(rgb.w,rgb.h));int w=std::max(1,int(std::round(rgb.w*s))),h=std::max(1,int(std::round(rgb.h*s)));
    std::vector<uint32_t> pixels(size_t(w)*h);parallelFor(0,h,[&](int y){int sy=std::min(rgb.h-1,int(y/s));for(int x=0;x<w;++x){int sx=std::min(rgb.w-1,int(x/s));const auto* p=&rgb.p[(size_t(sy)*rgb.w+sx)*3];pixels[size_t(y)*w+x]=0xff000000u|((p[0]>>8)<<16)|((p[1]>>8)<<8)|(p[2]>>8);}});return pixels;
}
}

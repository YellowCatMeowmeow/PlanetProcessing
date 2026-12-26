#include "core.h"
#include "observation.h"
#include <fstream>
#include <map>
#include <bit>
#include <cstring>
#include <intrin.h>
namespace sms {
static std::string trim(std::string s){auto first=s.find_first_not_of(' '),last=s.find_last_not_of(' ');return first==s.npos?"":s.substr(first,last-first+1);}
static std::map<std::string,std::string> readHeader(std::ifstream& file,uint64_t& cards,Observation* observation,
                                                   std::vector<std::string>* allCards=nullptr){
    std::map<std::string,std::string> values;std::vector<std::string> observedCards;bool ended=false;char card[80];
    while(cards<100000&&file.read(card,80)){++cards;std::string line(card,80),key=trim(line.substr(0,8));
        if(allCards)allCards->push_back(line);
        if(key=="END"){ended=true;break;}
        if(line[8]=='='){
            auto value=trim(line.substr(10));
            if(!value.empty()&&value.front()!='\''){auto comment=value.find('/');if(comment!=value.npos)value.resize(comment);}
            values[key]=trim(value);
            if(observation&&observationKeyword(key))observedCards.push_back(line);
        }}
    if(!ended||values["SIMPLE"]!="T")throw std::runtime_error("FITS primary image header is missing or invalid");
    if(observation)*observation=observationFromCards(values,std::move(observedCards));
    return values;
}
std::vector<std::string> readFitsHeaderCards(const fs::path& path){
    std::ifstream file(path,std::ios::binary);
    if(!file)throw std::runtime_error("Cannot read FITS header");
    std::vector<std::string> result;uint64_t cards=0;
    readHeader(file,cards,nullptr,&result);
    return result;
}
Observation readObservation(const fs::path& path){
    if(!isFitsPath(path))return {};
    std::ifstream file(path,std::ios::binary);if(!file)throw std::runtime_error("Cannot read FITS time");
    Observation observation;uint64_t cards=0;readHeader(file,cards,&observation);return observation;
}
Image readFits(const fs::path& path){return readFits(path,nullptr);}
Image readFits(const fs::path& path,Observation* observation){
    RasterSize original;return readFitsSampled(path,observation,{},original);
}
struct FitsLayout {int bits,w,h,c;double scale,zero;uint64_t bytesPerPixel;bool topDown;int bayer;};
static FitsLayout fitsLayout(std::ifstream& file,const fs::path& path,Observation* observation){
    if(!file)throw std::runtime_error("Cannot read FITS");
    uint64_t cards=0;auto values=readHeader(file,cards,observation);
    auto integer=[&](const char* key,int fallback=0){auto it=values.find(key);return it==values.end()?fallback:std::stoi(it->second);};
    auto real=[&](const char* key,double fallback){auto it=values.find(key);if(it==values.end())return fallback;auto s=it->second;std::replace(s.begin(),s.end(),'D','E');return std::stod(s);};
    int bits=integer("BITPIX"),axes=integer("NAXIS"),w=integer("NAXIS1"),h=integer("NAXIS2"),c=axes==3?integer("NAXIS3"):1;
    if((axes!=2&&axes!=3)||(c!=1&&c!=3)||(bits!=8&&bits!=16&&bits!=32&&bits!=-32&&bits!=-64))throw std::runtime_error("Supported FITS primary images: mono/RGB, BITPIX 8/16/32/-32/-64");
    if(w<=0||h<=0||uint64_t(w)*h*c>2000000000ULL)throw std::runtime_error("Invalid FITS dimensions");
    double scale=real("BSCALE",1),zero=real("BZERO",0);
    uint64_t offset=((cards*80+2879)/2880)*2880,bytesPerPixel=uint64_t(std::abs(bits)/8),bytes=uint64_t(w)*h*c*bytesPerPixel;
    if(fs::file_size(path)<offset+bytes)throw std::runtime_error("Truncated FITS pixel data");file.seekg(std::streamoff(offset));
    auto text=[&](const char* key){
        auto value=values[key];
        if(value.starts_with("'"))value=value.substr(1,value.find('\'',1)-1);
        value=trim(value);
        for(char& ch:value)if(ch>='a'&&ch<='z')ch=char(ch-'a'+'A');
        return value;
    };
    int bayer=0;
    if(c==1){
        const std::array<std::string_view,4> patterns{"RGGB","GRBG","GBRG","BGGR"};
        const auto pattern=text("BAYERPAT");
        const auto found=std::find(patterns.begin(),patterns.end(),pattern);
        if(found!=patterns.end())bayer=8+int(found-patterns.begin());
    }
    return {bits,w,h,c,scale,zero,bytesPerPixel,text("ROWORDER")=="TOP-DOWN",bayer};
}
RasterInfo inspectFits(const fs::path& path){
    std::ifstream file(path,std::ios::binary);const auto header=fitsLayout(file,path,nullptr);
    return {header.w,header.h,header.c,header.bayer};
}
Image readFitsSampled(const fs::path& path,Observation* observation,RasterSize limit,RasterSize& original){
    std::ifstream file(path,std::ios::binary);
    const auto [bits,w,h,c,scale,zero,bytesPerPixel,topDown,bayer]=fitsLayout(file,path,observation);
    const double normalization=bits==8?255:bits==16?(zero==32768?65535:32767):bits==32?(zero==2147483648.?4294967295.:2147483647.):1;
    original={w,h};const auto size=original.fit(limit);Image image(size.w,size.h,c);
    std::vector<uint8_t> row(size_t(w)*bytesPerPixel);std::vector<size_t> columns(size.w);
    for(int x=0;x<size.w;++x)columns[x]=size_t(int64_t(x)*w/size.w)*bytesPerPixel;
    const bool sampled=size.w!=w||size.h!=h;
    auto scaled=[&](double value){return float((value*scale+zero)/normalization);};
    auto checked=[](float value){if(!std::isfinite(value))throw std::runtime_error("Nonfinite FITS pixels are unsupported");return value;};
    auto scan=[&](auto decode){
        for(int ch=0;ch<c;++ch){
            int outY=topDown?0:size.h-1;
            for(int rowIndex=0;rowIndex<h;++rowIndex){
                const int y=topDown?rowIndex:h-1-rowIndex;
                if(!file.read(reinterpret_cast<char*>(row.data()),std::streamsize(row.size())))throw std::runtime_error("FITS read failed");
                // Validate omitted samples as well, including scaled integer overflow.
                if(sampled&&(bits<0||scale!=1||std::abs(zero)>4294967295.))
                    for(size_t i=0;i<row.size();i+=bytesPerPixel)checked(decode(row.data()+i));
                if(outY<0||outY>=size.h||y!=int64_t(outY)*h/size.h)continue;
                float* dst=&image.at(0,outY,ch);
                if(!sampled)for(int x=0;x<w;++x)dst[size_t(x)*c]=checked(decode(row.data()+size_t(x)*bytesPerPixel));
                else for(int x=0;x<size.w;++x)dst[size_t(x)*c]=checked(decode(row.data()+columns[x]));
                outY+=topDown?1:-1;
            }
        }
    };
    auto u16=[](const uint8_t* p){uint16_t n;std::memcpy(&n,p,2);return _byteswap_ushort(n);};
    auto u32=[](const uint8_t* p){uint32_t n;std::memcpy(&n,p,4);return uint32_t(_byteswap_ulong(n));};
    auto u64=[](const uint8_t* p){uint64_t n;std::memcpy(&n,p,8);return _byteswap_uint64(n);};
    if(bits==-32&&scale==1&&zero==0)scan([&](auto p){return std::bit_cast<float>(u32(p));});
    else if(bits==-32)scan([&](auto p){return scaled(std::bit_cast<float>(u32(p)));});
    else if(bits==-64)scan([&](auto p){return scaled(std::bit_cast<double>(u64(p)));});
    else if(bits==32)scan([&](auto p){return scaled(std::bit_cast<int32_t>(u32(p)));});
    else if(bits==16)scan([&](auto p){return scaled(std::bit_cast<int16_t>(uint16_t(u16(p))));});
    else scan([&](auto p){return scaled(*p);});
    return image;
}
}

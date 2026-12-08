#include "workflow.h"
#include "media.h"
#include "native_paths.h"
#include <iomanip>
#include <cwctype>
#include <sstream>
#include <unordered_map>

namespace sms {
namespace {
std::pair<int,int> clipBounds(const SerInfo& info,const Options& options){
    const auto& clip=*options.clips;
    if(clip.first<0||clip.last<-1||clip.length<1||clip.interval<1)
        throw std::runtime_error("Invalid recording clip range, length or interval");
    int last=std::min(options.last<0?int(info.frames)-1:options.last,clip.last<0?int(info.frames)-1:clip.last);
    return {std::max(options.first,clip.first),last};
}
std::wstring padFrame(int index){
    std::wstring value=std::to_wstring(index);
    if(value.size()<8)value.insert(0,8-value.size(),L'0');
    return value;
}
}

int recordingClipCount(const SerInfo& info,const Options& options){
    if(!options.clips)return 0;
    auto [first,last]=clipBounds(info,options);
    int64_t remaining=int64_t(last)-first+1-options.clips->length;
    if(remaining<0)throw std::runtime_error("The selected range is shorter than one complete recording clip");
    return int(1+remaining/options.clips->interval);
}
Options recordingClip(const SerInfo& info,const Options& options,int index){
    if(index<0||index>=recordingClipCount(info,options))throw std::runtime_error("Invalid recording clip index");
    Options job=options;
    job.first=clipBounds(info,options).first+index*options.clips->interval;
    job.last=job.first+options.clips->length-1;
    job.output/=L"clip_"+padFrame(job.first)+L"_"+padFrame(job.last);
    job.clips.reset();
    return job;
}
std::wstring renderOutputName(const std::wstring& pattern,const SerInfo& info,const Options& options,
                              const Analysis& analysis,int count,float percent,bool sharpened){
    const auto& naming=options.naming;
    const auto& labels=naming.labels;
    bool limited=options.first>0||options.last>=0||options.maxFrames>0||options.step!=1;
    std::wstring quota=labels[0]+std::to_wstring(count);
    if(percent>0){
        std::wostringstream value;
        value.imbue(std::locale::classic());
        value<<percent;
        quota=labels[1]+value.str();
    }
    auto token=[&](std::wstring_view key)->std::wstring{
        if(key==L"bn")return info.source.stem().wstring();
        if(key==L"ff")return limited?L"F"+std::to_wstring(options.first)+L"-"+std::to_wstring(options.last<0?int(info.frames)-1:options.last):L"";
        if(key==L"li")return labels[limited?14:13];
        if(key==L"ei")return labels[options.expand?12:11];
        if(key==L"sc")return quota;
        if(key==L"qe")return labels[options.qualityEstimator==QualityEstimator::Laplacian?3:2]+std::to_wstring(analysis.effectiveNoise);
        if(key==L"ac")return labels[4]+std::to_wstring(analysis.aps.size());
        if(key==L"ri")return labels[options.drizzle==1.5f?6:options.drizzle==3?7:options.drizzle==2?8:5];
        if(key==L"rs")return labels[sharpened?10:9];
        if(key==L"lg")return labels[options.localQuality?15:16];
        throw std::runtime_error("Unknown output naming token: "+utf8(std::wstring(key)));
    };
    std::wistringstream fields(pattern);
    std::wstring field,name;
    bool wrote=false;
    while(fields>>field){
        std::wstring value;
        for(size_t i=0;i<field.size();){
            if(field[i]!=L'['){value.push_back(field[i++]);continue;}
            auto end=field.find(L']',i+1);
            if(end==field.npos)throw std::runtime_error("Unclosed output naming token");
            value+=token(std::wstring_view(field).substr(i+1,end-i-1));
            i=end+1;
        }
        if(value.empty()&&naming.omitEmpty)continue;
        if(wrote)name+=naming.separator;
        name+=value;
        wrote=true;
    }
    if(name.empty()||name.size()>220||name.back()==L'.'||name.back()==L' '||
       name.find_first_of(L"\\/:*?\"<>|")!=name.npos||
       std::any_of(name.begin(),name.end(),[](wchar_t c){return c<32;}))
        throw std::runtime_error("Output template must produce a valid Windows filename");
    auto device=fs::path(name).stem().wstring();
    for(auto& ch:device)ch=wchar_t(std::towupper(ch));
    if(device==L"CON"||device==L"PRN"||device==L"AUX"||device==L"NUL"||
       (device.size()==4&&(device.starts_with(L"COM")||device.starts_with(L"LPT"))&&device.back()>=L'0'&&device.back()<=L'9'))
        throw std::runtime_error("Output template produced a reserved Windows name");
    return name;
}
uint32_t exportForDeTeCt(const SerReader& source,const Options& options,const fs::path& program,
                        const fs::path& directory,std::atomic<bool>* cancel){
    const QFileInfo executable(pp::fileName(program));
#ifdef _WIN32
    if(!executable.isFile()||executable.suffix().compare("exe",Qt::CaseInsensitive)!=0)
#else
    if(!executable.isFile()||!executable.isExecutable())
#endif
        throw std::runtime_error("Select the DeTeCt executable first");
    auto frames=frameIndices(source.info,options);
    auto folder=fs::absolute(directory);
    fs::create_directories(folder.parent_path());
    uint64_t frameBytes=source.info.format=="SER"?source.info.frameBytes:
        uint64_t(source.info.w)*source.info.h*source.info.channels()*2;
    if(fs::space(folder.parent_path()).available<178+frames.size()*(frameBytes+8))
        throw std::runtime_error("Not enough disk space for the DeTeCt recording. Select a smaller frame range.");
    if(!fs::create_directory(folder))throw std::runtime_error("Choose a new DeTeCt output folder");
    auto recording=folder/(source.info.source.stem().wstring()+L".ser");
    source.exportSer(recording,frames,cancel);
    return launchDeTeCt(program,recording);
}
std::vector<uint32_t> bestFrameIndices(const Analysis& analysis,int count){
    if(count<=0)throw std::runtime_error("Enter a positive export frame count");
    std::vector<uint32_t> indices;
    for(const auto& frame:analysis.frames){
        if(frame.valid)indices.push_back(frame.index);
        if(indices.size()>=size_t(count))break;
    }
    if(indices.empty())throw std::runtime_error("No valid frames to export");
    std::sort(indices.begin(),indices.end());
    return indices;
}
int requestedFrameCount(const Options& options,const Analysis& analysis){
    if(!options.counts.empty())return options.counts.front();
    if(!options.percentages.empty())
        return std::max(1,int(std::round(analysis.frames.size()*(double(options.percentages.front())/100))));
    return int(analysis.frames.size());
}
void exportImages(Pipeline& pipeline,const fs::path& directory,const std::vector<uint32_t>& frames,
                  const Analysis* stabilized,Resampling resampling,Progress progress){
    if(frames.empty())throw std::runtime_error("No frames to export");
    if(!fs::create_directory(directory))throw std::runtime_error("Choose a new folder for the exported frames");
    std::unordered_map<uint32_t,const FrameScore*> transforms;
    if(stabilized)for(const auto& frame:stabilized->frames)transforms.emplace(frame.index,&frame);
    for(size_t i=0;i<frames.size();++i){
        pipeline.checkCancel();
        auto frame=pipeline.load(frames[i]);
        if(stabilized){
            auto match=transforms.find(frames[i]);
            if(match==transforms.end()||!match->second->valid)continue;
            frame=warpRigid(frame,match->second->shift,match->second->angle,resampling);
        }
        std::wostringstream name;
        name<<L"frame_"<<std::setw(9)<<std::setfill(L'0')<<frames[i]<<L".tif";
        writeTiff(directory/name.str(),frame);
        if(progress&&(i%8==0||i+1==frames.size()))progress("Exporting frames",int(i+1),int(frames.size()));
    }
}
}

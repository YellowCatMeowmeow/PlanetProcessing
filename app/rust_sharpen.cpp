#include "rust_sharpen.h"
#include "compat_processing.h"
#include "preview_service.h"
#include "work_progress.h"
#include "pp_ffi.h"
#include <QElapsedTimer>
#include <QJsonObject>
#include <QJsonDocument>
#include <QMap>

#include <iostream>

namespace {
struct KernelTiming { int cpu=0,gpu=0; qint64 nanos=0; };
thread_local bool collectTimings=false;
thread_local QMap<QString,KernelTiming> kernelTimings;

PpLimb rustLimb(const LimbProtection& p){
    return {p.cx,p.cy,p.rx,p.ry,p.angle,p.inset,p.feather};
}

PpWavelet waveletSettings(const QString& op,const Params& p){
    PpWavelet settings{};
    if(op=="rwv-wavelets"||(op=="wavelet-layers"&&p.value("wavelet-mode")=="rwv")){
        const auto preset=readWaveletPreset(p);
        settings.mode=PP_WAVELET_RWV;
        settings.linked=preset.linked;
        for(size_t i=0;i<preset.layers.size();++i){
            const auto& layer=preset.layers[i];
            settings.sigma[i]=layer.sigma;
            settings.gains[i]=layer.gain;
            settings.denoise[i]=layer.denoise;
        }
        return settings;
    }
    settings.noise=number(p,"noise",0,0,100);
    if(op=="wavelet-layers"){
        settings.mode=PP_WAVELET_LAYERS;
        for(int i=0;i<6;++i)settings.gains[i]=number(p,QString("layer-%1").arg(i+1),i==0?50.:0.,-100,400);
    }else{
        settings.mode=PP_WAVELET_BANDS;
        settings.hf_size=number(p,"hfSize",1,.25,64);
        settings.hf_gain=number(p,"hfGain",80,0,400);
        settings.lf_size=number(p,"lfSize",12,.25,64);
        settings.lf_gain=number(p,"lfGain",0,0,400);
    }
    return settings;
}

PpUnsharp unsharpSettings(const QString& op,const Params& p){
    const auto mode=op=="imppg-fixed-usm"?QString("fixed"):
        op=="imppg-usm"?QString("adaptive"):p.value("usm-mode","classic");
    PpUnsharp settings{};
    if(mode=="classic"){
        settings.mode=PP_USM_CLASSIC;
        settings.amount=number(p,"amount",.5,0,5);
        return settings;
    }
    if(mode!="fixed"&&mode!="adaptive")throw std::runtime_error("未知反锐化增益方式");
    settings.sigma=number(p,"sigma",1.5,.2,8);
    settings.min_gain=number(p,"min",1,0,5);
    settings.max_gain=number(p,"max",1.5,0,5);
    settings.threshold=number(p,"threshold",.25,0,1);
    settings.width=number(p,"width",.1,.001,1);
    const bool fixed=mode=="fixed";
    settings.mode=fixed?PP_USM_FIXED:PP_USM_ADAPTIVE;
    settings.amount=number(p,fixed&&op=="unsharp"?"fixed-gain":"amount",1.5,0,5);
    return settings;
}
}

bool usesRustSharpening(const QString& op){
    return op=="wavelet"||op=="wavelet-layers"||op=="rwv-wavelets"||op=="rl"||op=="richardson-lucy"
        ||op=="wiener"||op=="unsharp"||op=="imppg-fixed-usm"||op=="imppg-usm";
}

void beginSharpenTimings(){
    kernelTimings.clear();
    collectTimings=true;
}

QJsonArray takeSharpenTimings(){
    collectTimings=false;
    QJsonArray results;
    for(auto it=kernelTimings.cbegin();it!=kernelTimings.cend();++it){
        results.append(QJsonObject{{"operation",it.key()},{"cpu_calls",it->cpu},{"gpu_calls",it->gpu},
                                   {"elapsed_ms",it->nanos/1.e6}});
    }
    kernelTimings.clear();
    return results;
}

sms::Image rustSharpen(sms::Image image,const QString& op,const Params& p,const sms::Observation& observation){
    checkPreviewCancellation();
    QElapsedTimer clock;
    if(collectTimings)clock.start();
    PpImageBuffers pixels{image.p.data(),image.p.data(),image.p.size(),
        uint32_t(image.w),uint32_t(image.h),uint32_t(image.c)};
    PpSharpenOptions options{};
    PpLimb limb{};
    if(p.value("edge-rind")=="1"){
        limb=rustLimb(resolvePlanetLimb(image,p,observation));
        options.limb=&limb;
    }else if(op=="wavelet"){
        const auto geometry=resolveDerotatedLimb(QJsonDocument::fromJson(p.value("limb-geometry").toUtf8()).object(),image.w,image.h,
            number(p,"limb-protection",8,0,64));
        if(geometry){
            limb=rustLimb(*geometry);
            options.luminance_limb=&limb;
        }
    }
    PpComputeResult actual{};
    PpStatus result=PP_INTERNAL_ERROR;
    if(op=="wavelet"||op=="wavelet-layers"||op=="rwv-wavelets"){
        const auto settings=waveletSettings(op,p);
        result=pp_wavelet(&pixels,&settings,&options,&actual);
    }else if(op=="rl"||op=="richardson-lucy"){
        struct IterationProgress { bool report; int previous=-1; };
        IterationProgress progress{p.value("report-iterations")=="1"};
        if(progress.report||previewCancelFlag){
            options.user=&progress;
            options.progress=[](uint32_t done,uint32_t total,void* user)->int32_t{
                if(previewCancelled())return 0;
                auto& state=*static_cast<IterationProgress*>(user);
                if(state.report&&int(done)>state.previous){
                    pp::workProgress("Richardson–Lucy 反卷积迭代",done,total);
                    state.previous=int(done);
                }
                return 1;
            };
        }
        PpRichardsonLucy settings{number(p,"psf",2.5,.1,10),number(p,"blend",.65,0,1),
            uint32_t(number(p,"iterations",8,1,60)),uint32_t(p.value("dark-mask","启用")=="启用"),
            uint32_t(p.value("deringing")=="启用"),0,0,nullptr};
        sms::Image psf;
        const auto path=p.value("psf-file");
        if(!path.isEmpty()){
            psf=sms::readImage(path.toStdWString());
            if(psf.c!=1||psf.w%2==0||psf.h%2==0||psf.w>129||psf.h>129)
                throw std::runtime_error("自定义 PSF 须是奇数宽高的单色图，最多 129×129");
            double sum=0;
            for(const auto weight:psf.p){
                if(!std::isfinite(weight)||weight<0)throw std::runtime_error("PSF 不可包含负值或非有限值");
                sum+=weight;
            }
            if(sum<=0)throw std::runtime_error("PSF 权重之和必须大于 0");
            settings.psf_width=uint32_t(psf.w);
            settings.psf_height=uint32_t(psf.h);
            settings.psf=psf.p.data();
        }
        result=pp_richardson_lucy(&pixels,&settings,&options,&actual);
    }else if(op=="wiener"){
        const PpWiener settings{number(p,"strength",1,0,6),number(p,"psf",1,.1,6)};
        result=pp_wiener(&pixels,&settings,&options,&actual);
    }else{
        const auto settings=unsharpSettings(op,p);
        result=pp_unsharp(&pixels,&settings,&options,&actual);
    }
    if(result==PP_CANCELLED)throw std::runtime_error("Preview cancelled");
    if(result!=PP_OK)throw std::runtime_error(("Rust 锐化失败："+op+" ("+QString::number(result)+")").toStdString());
    if(collectTimings){
        auto& timing=kernelTimings[op];
        timing.nanos+=clock.nsecsElapsed();
        if(actual.backend==PP_COMPUTE_GPU)++timing.gpu;else ++timing.cpu;
    }
    checkPreviewCancellation();
    if(qEnvironmentVariable("PP_COMPUTE_LOG")=="1"){
        std::clog<<"pp_image "<<op.toStdString()<<" backend=";
        if(actual.backend==PP_COMPUTE_GPU)std::clog<<"GPU adapter "<<actual.adapter_index;
        else std::clog<<"CPU";
        std::clog<<'\n';
    }
    return image;
}

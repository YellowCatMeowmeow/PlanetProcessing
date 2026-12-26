#include "session.h"
#include <windows.h>
#include <fstream>
#include <iomanip>
#include <map>
#include <sstream>

namespace sms {
namespace {
std::string trim(std::string text){
    auto first=text.find_first_not_of(" \t\r\n");
    if(first==text.npos)return {};
    auto last=text.find_last_not_of(" \t\r\n");
    return text.substr(first,last-first+1);
}
std::wstring decodePath(const std::string& bytes){
    if(bytes.empty())return {};
    if(MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,bytes.data(),int(bytes.size()),nullptr,0))
        return wide(bytes);
    int count=MultiByteToWideChar(CP_ACP,0,bytes.data(),int(bytes.size()),nullptr,0);
    std::wstring result(count,L'\0');
    MultiByteToWideChar(CP_ACP,0,bytes.data(),int(bytes.size()),result.data(),count);
    return result;
}
bool affirmative(const std::string& value){return value=="True"||value=="true"||value=="1";}
std::string truth(bool value){return value?"True":"False";}
constexpr const char* namingLabels[]{
    "_stack_filename_sc_f","_stack_filename_sc_p","_stack_filename_qe_gradient","_stack_filename_qe_laplace",
    "_stack_filename_ac","_stack_filename_ri_none","_stack_filename_ri_drizzle15","_stack_filename_ri_drizzle30",
    "_stack_filename_ri_resample20","_stack_filename_rs_raw","_stack_filename_rs_conv","_stack_filename_ei_none",
    "_stack_filename_ei_expand","_stack_filename_li_none","_stack_filename_li_limit","_stack_filename_lg_local","_stack_filename_lg_global"
};
Rect parseRect(const std::string& value){
    Rect result;
    std::istringstream stream(value);
    if(!(stream>>result.x>>result.y>>result.w>>result.h))throw std::runtime_error("Invalid session rectangle");
    return result;
}
}

As4Session readAs4Session(const fs::path& path){
    std::ifstream input(path,std::ios::binary);
    if(!input)throw std::runtime_error("Cannot open AS4 session");
    std::string line;
    if(!std::getline(input,line))throw std::runtime_error("Empty AS4 session");
    if(line.starts_with("\xef\xbb\xbf"))line.erase(0,3);
    if(trim(line)!="<AutoStakkert>")throw std::runtime_error("Invalid AS4 session header");
    enum class Section{Other,Files,Settings,Points};
    Section section=Section::Other;
    std::map<std::string,std::string> settings;
    As4Session session;
    size_t bytes=0;
    while(std::getline(input,line)){
        bytes+=line.size()+1;
        if(bytes>16*1024*1024)throw std::runtime_error("AS4 settings section is too large");
        line=trim(std::move(line));
        if(line.empty())continue;
        if(line=="Files"){section=Section::Files;continue;}
        if(line=="Settings"){section=Section::Settings;continue;}
        if(line=="Alignment Points"){section=Section::Points;continue;}
        if(section==Section::Files&&line.starts_with("file ")){
            auto name=trim(line.substr(4));
            if(name.size()>1&&name.front()=='\"'&&name.back()=='\"')name=name.substr(1,name.size()-2);
            fs::path source=decodePath(name);
            if(source.is_relative())source=path.parent_path()/source;
            session.sources.push_back(std::move(source));
        }else if(section==Section::Settings&&line.starts_with('_')){
            auto space=line.find_first_of(" \t");
            settings[line.substr(0,space)]=space==line.npos?std::string{}:trim(line.substr(space));
        }else if(section==Section::Points){
            if(!line.starts_with("ap "))break;
            AP point;
            std::istringstream values(line.substr(3));
            if(!(values>>point.size>>point.x>>point.y))throw std::runtime_error("Invalid alignment point in AS4 session");
            session.options.manualAPs.push_back(point);
        }
    }
    if(settings.empty())throw std::runtime_error("AS4 session contains no settings");
    auto value=[&](const char* key){auto it=settings.find(key);return it==settings.end()?std::string{}:it->second;};
    auto flag=[&](const char* key,bool fallback=false){auto s=value(key);return s.empty()?fallback:affirmative(s);};
    auto whole=[&](const char* key,int fallback){
        auto s=value(key);
        if(s.empty())return fallback;
        size_t end=0;
        int result=std::stoi(s,&end);
        if(end!=s.size())throw std::runtime_error(std::string("Invalid AS4 integer: ")+key);
        return result;
    };
    auto number=[&](const char* key,float fallback){
        auto s=value(key);
        if(s.empty())return fallback;
        size_t end=0;
        float result=std::stof(s,&end);
        if(end!=s.size()||!std::isfinite(result))throw std::runtime_error(std::string("Invalid AS4 number: ")+key);
        return result;
    };
    auto pathValue=[&](const char* key){
        fs::path result=decodePath(value(key));
        if(!result.empty()&&result.is_relative())result=path.parent_path()/result;
        return result;
    };
    auto& o=session.options;
    o.target=value("_stabilization_type")=="Planet"?Options::Target::Planet:Options::Target::Surface;
    o.autoAnchor=o.target==Options::Target::Surface&&flag("_stabilization_surface_find_anchor");
    if(o.target==Options::Target::Surface&&settings.contains("_stabilization_surface_expand")){
        o.expand=flag("_stabilization_surface_expand");
        o.cropValid=!o.expand;
    }
    o.planetCentroid=flag("_stabilization_planet_dynamic",true);
    o.planetThreshold=number("_sms_planet_threshold",number("_stabilization_planet_threshold",25)/100);
    o.qualityEstimator=value("_quality_type").starts_with("Lap")?QualityEstimator::Laplacian:QualityEstimator::Gradient;
    o.noiseRobust=flag("_quality_auto")?0:whole("_quality_gradient_noise_robust",4);
    o.localQuality=flag("_quality_gradient_local",true);
    o.referenceFrames=std::max(1,whole("_reference_num_frames",16));
    o.referenceCenterPercent=number("_reference_midpoint_percentage",100);
    if(flag("_reference_size_auto"))o.referenceMode=Options::ReferenceMode::Automatic;
    if(flag("_reference_size_percentage")){
        o.referenceMode=Options::ReferenceMode::Percentage;
        o.referencePercent=number("_sms_reference_percent",20);
        if(!settings.contains("_sms_reference_percent"))session.notices.push_back("Review the percentage used to build the reference.");
    }
    o.doubleReference=flag("_reference_last_stack");
    o.threads=whole("_status_num_cores",0);
    o.apSize=whole("_frameview_ap_size",64);
    o.apMinBrightness=number("_frameview_ap_min_bright",10)/255;
    o.apCloseToEdge=flag("_frameview_ap_close_to_edge");
    o.multiScale=flag("_frameview_ap_double_ap_grid",true);
    o.manualAPMode=!o.manualAPs.empty();
    if(flag("_limit_active")){
        o.first=whole("_limit_min",0);
        o.last=whole("_limit_max",-1);
    }
    if(flag("_menu_advanced_discard_worst"))
        o.keepBestPercent=100*number("_menu_advanced_discard_worst_ratio_to_keep",.99f);
    o.rejectAbrupt=flag("_menu_advanced_detect_abrupt_artifacts");
    o.transparencyRecovery=flag("_menu_advanced_variable_transparency_recovery");
    o.ultraSmooth=flag("_menu_advanced_ultra_smooth");
    o.trackingBuffer=flag("_menu_memory_usage_buffering",true);
    o.showHistogram=flag("_frameview_visualisation_draw_hist");
    o.showAlignmentPoints=flag("_frameview_visualisation_draw_aps",true);
    o.previewGain=flag("_frameview_scaling_auto",true)?0:1+std::clamp(whole("_frameview_scaling_range",0),0,8);
    if(flag("_expand_active")||value("_expand_active")=="2"){
        int last=whole("_expand_max",-1);
        o.clips=RecordingClips{whole("_expand_min",0),last,whole("_expand_num_frames",20),whole("_expand_between",5)};
    }
    o.sigmaPasses=std::clamp(int(number("_sms_sigma_passes",1)),1,2);
    o.preGain=number("_sms_pre_gain",1);
    if(settings.contains("_sms_first_angle"))o.rotationEndpoints=std::pair{number("_sms_first_angle",0),number("_sms_last_angle",0)};
    if(value("_sms_gradient")=="horizontal")o.qualityEstimator=QualityEstimator::Horizontal;
    o.sigmaClip=number("_sms_sigma_clip",0);
    if(!settings.contains("_sms_sigma_clip")&&number("_experimental_sigma_clipping",0)>0)
        session.notices.emplace_back("Review the sigma clipping threshold before stacking.");
    o.exhaustiveSearch=flag("_menu_advanced_brute_force");
    o.rowNoise=flag("_menu_image_calibration_row_noise");
    o.columnNoise=flag("_menu_image_calibration_column_noise");
    o.backgroundPercentile=number("_experimental_row_column_calibration_offset_percentile_sampling",6);
    if(flag("_menu_image_calibration_new_background"))
        o.backgroundValue=number("_experimental_row_column_calibration_fixed_background_value",10);
    if(flag("_experimental_rotation_enabled")){
        o.observerRotation=ObserverRotation{number("_experimental_rotation_observer_latitude",0),
            number("_experimental_rotation_object_altitude",0),number("_experimental_rotation_object_azimuth",0),
            number("_experimental_rotation_recording_duration",0),flag("_sms_reverse_field_rotation")};
        float first=number("_experimental_rotation_first_frame",0),last=number("_experimental_rotation_last_frame",0);
        if(first>=0&&last>first&&double(last)<=INT_MAX&&std::floor(first)==first&&std::floor(last)==last){
            o.observerRotation->firstFrame=int(first);
            o.observerRotation->lastFrame=int(last);
        }
        session.notices.emplace_back("Review the observation duration and field rotation sign for this camera.");
    }
    if(flag("_experimental_pre_processing_horizontal_blur_enabled"))
        o.blurHorizontal=std::clamp(number("_experimental_pre_processing_horizontal_blur",15)/3,0.f,20.f);
    if(flag("_experimental_pre_processing_vertical_blur_enabled"))
        o.blurVertical=std::clamp(number("_experimental_pre_processing_vertical_blur",15)/3,0.f,20.f);
    o.dark=pathValue("_menu_image_calibration_master_dark");
    o.flat=pathValue("_menu_image_calibration_master_flat");
    o.defectMap=pathValue("_menu_image_calibration_dead_pixel_map");
    auto color=value("_menu_color");
    for(auto [name,id]:{std::pair{"Grayscale",0},std::pair{"Mono",0},std::pair{"RGGB",8},std::pair{"GRBG",9},std::pair{"GBRG",10},std::pair{"BGGR",11},std::pair{"RGB",100},std::pair{"BGR",101},
        std::pair{"CYYM",16},std::pair{"YCMY",17},std::pair{"YMCY",18},std::pair{"MYYC",19}})
        if(color==name||color=="Force "+std::string(name))o.colorOverride=id;
    if(auto type=value("_stack_type");!type.empty()){
        o.outputTiff=type=="tif"||type=="tiff";
        o.outputPng=type=="png";
        o.outputFits=type=="fit"||type=="fits";
        if(!o.outputTiff&&!o.outputPng&&!o.outputFits){
            o.outputTiff=true;
            session.notices.push_back("Output format changed to TIFF. The session requested "+type+".");
        }
    }
    auto compression=value("_stack_tif_options");
    if(compression=="LZW")o.tiffCompression=TiffCompression::Lzw;
    if(compression=="ZIP"||compression=="Deflate")o.tiffCompression=TiffCompression::Zip;
    o.forceRgb=flag("_stack_force_rgb");
    o.percentages.clear();
    for(int i=1;i<=4;++i){
        auto suffix=std::to_string(i);
        float percentage=number(("_stack_frames_percentage_"+suffix).c_str(),0);
        int count=whole(("_stack_frames_num_"+suffix).c_str(),0);
        if(percentage>0)o.percentages.push_back(percentage);
        if(count>0)o.counts.push_back(count);
    }
    if(o.percentages.empty()&&o.counts.empty())o.percentages={20,50,80};
    if(flag("_stack_normalize_stack"))o.normalizeTo=number("_stack_normalize_stack_percentage",70)/100;
    o.normalizeRgb=flag("_stack_normalize_stack_independant_rgb");
    if(flag("_stack_sharpened"))o.sharpenAmount=number("_sms_sharpen_amount",.5f);
    o.sharpenFilter=pathValue("_sms_sharpen_filter");
    o.sharpRawBlend=number("_stack_sharpened_raw_blend",0)/100;
    o.rgbAlign=flag("_stack_rgb_align");
    o.outputPrefix=decodePath(value("_stack_output_prefix"));
    o.outputSubfolders=flag("_stack_save_in_folders");
    o.naming.file=decodePath(value("_stack_filename_single_format"));
    o.naming.folderFile=decodePath(value("_stack_filename_folder_format"));
    if(settings.contains("_stack_filename_folder"))o.naming.folder=decodePath(value("_stack_filename_folder"));
    if(settings.contains("_stack_filename_delimiter"))o.naming.separator=decodePath(value("_stack_filename_delimiter"));
    o.naming.omitEmpty=flag("_stack_filename_delimiter_only_non_empty",true);
    for(size_t i=0;i<std::size(namingLabels);++i)
        if(settings.contains(namingLabels[i]))o.naming.labels[i]=decodePath(value(namingLabels[i]));
    auto resize=value("_advanced_drizzle_resample");
    if(resize.find("1.5")!=resize.npos)o.drizzle=1.5f;
    if(resize.find("3.0")!=resize.npos)o.drizzle=3;
    if(resize.find("2.0")!=resize.npos){o.drizzle=2;o.cubicSupersampling=true;}
    session.nativeCoordinates=flag("_sms_native_coordinates");
    if(session.nativeCoordinates){
        if(auto roi=value("_sms_roi");!roi.empty())o.roi=parseRect(roi);
        if(auto anchor=value("_sms_anchor");!anchor.empty())o.anchor=parseRect(anchor);
        o.colorOverride=whole("_sms_color_override",o.colorOverride);
        o.rawCfaDrizzle=flag("_sms_raw_cfa_drizzle");
        o.cubicSupersampling=flag("_sms_cubic_supersampling",o.cubicSupersampling);
        o.drizzle=number("_sms_drizzle",o.drizzle);
        o.pixfrac=number("_sms_pixfrac",o.pixfrac);
        if(const auto kernel=value("_sms_drizzle_kernel");!kernel.empty())
            o.drizzleKernel=parseDrizzleKernel(kernel);
        o.drizzleSigma=number("_sms_drizzle_sigma",o.drizzleSigma);
        o.drizzleQualityWeights=flag("_sms_drizzle_quality_weights");
        o.drizzleFluxNormalize=flag("_sms_drizzle_flux_normalize");
        o.recenterBayer=flag("_sms_drizzle_recenter");
        o.cfaRgbAlign=flag("_sms_cfa_rgb_align");
        o.normalizeTo=number("_sms_normalize_to",o.normalizeTo);
        o.sharpRawBlend=number("_sms_sharp_raw_blend",o.sharpRawBlend);
        o.step=whole("_sms_step",o.step);
        o.maxFrames=whole("_sms_max_frames",o.maxFrames);
        o.referenceIndex=whole("_sms_reference_index",o.referenceIndex);
        o.searchRadius=whole("_sms_search_radius",o.searchRadius);
        o.apMinContrast=number("_sms_ap_min_contrast",o.apMinContrast);
        o.apMinBrightness=number("_sms_ap_min_brightness",o.apMinBrightness);
        o.apMinCenterBrightness=number("_sms_ap_min_center_brightness",o.apMinCenterBrightness);
        o.local=flag("_sms_local",o.local);
        o.invertEndian=flag("_sms_invert_endian");
        o.coupledSubpixel=flag("_sms_coupled_subpixel",true);
        o.autoRotation=flag("_sms_auto_rotation");
        o.rotationRate=number("_sms_rotation_rate",0);
        o.maxRotation=number("_sms_max_rotation",3);
        o.fps=number("_sms_fps",0);
        o.saveCoverage=flag("_sms_coverage",true);
        o.manualAPMode=flag("_sms_manual_ap",o.manualAPMode);
        std::istringstream excluded(value("_sms_excluded"));
        uint32_t index=0;
        while(excluded>>index)o.excluded.push_back(index);
        auto method=value("_sms_method");
        if(method=="speckle")o.method=Options::Method::Speckle;
        if(method=="fourier")o.method=Options::Method::Fourier;
        o.speckleStrength=number("_sms_speckle_strength",o.speckleStrength);
        o.speckleCutoff=number("_sms_speckle_cutoff",o.speckleCutoff);
        o.speckleMaxGain=number("_sms_speckle_gain",o.speckleMaxGain);
        o.fourierPower=number("_sms_fourier_power",o.fourierPower);
        o.fourierStrength=number("_sms_fourier_strength",o.fourierStrength);
        o.chromaPrefilter=number("_sms_chroma_prefilter",o.chromaPrefilter);
        o.resampling=flag("_sms_linear")?Resampling::Linear:Resampling::Cubic;
        o.cropValid=flag("_sms_crop_valid");
        o.expand=flag("_sms_expand");
        o.outputTiff=flag("_sms_output_tiff",o.outputTiff);
        o.outputPng=flag("_sms_output_png",o.outputPng);
        o.outputFits=flag("_sms_output_fits",o.outputFits);
    }else{
        int width=whole("_frameview_size_width",0),height=whole("_frameview_size_height",0);
        if(width>0&&height>0&&width<=8192&&height<=8192)
            session.canvas={whole("_frameview_size_offset_x",0),whole("_frameview_size_offset_y",0),8*width,8*height};
        if(o.blurHorizontal||o.blurVertical)session.notices.push_back("Review the imported Gaussian prefilter radius.");
        if(o.target==Options::Target::Surface&&!o.autoAnchor){
            session.anchorOffsetX=whole("_frameview_anchor_offset_x",0);
            session.anchorOffsetY=whole("_frameview_anchor_offset_y",0);
            session.anchorDivider=std::clamp(whole("_frameview_anchor_size_divider",0),0,64);
        }
    }
    for(auto [key,notice]:{
        std::pair{"_stack_send_to_registax","Choose the post-processing application explicitly."},
        std::pair{"_stack_send_to_photoshop","Choose the post-processing application explicitly."},
        std::pair{"_stack_send_to_detect","Planetary impact detection requires the external detector."}})
        if(flag(key))session.notices.emplace_back(notice);
    return session;
}

void fitSessionToSource(As4Session& session,const SerInfo& info){
    auto& o=session.options;
    if(!session.nativeCoordinates&&session.canvas.w&&session.canvas.h){
        int64_t x=(info.w-session.canvas.w)/2+int64_t(session.canvas.x);
        int64_t y=(info.h-session.canvas.h)/2+int64_t(session.canvas.y);
        if(x>=0&&y>=0&&x+session.canvas.w<=info.w&&y+session.canvas.h<=info.h){
            o.roi={int(x),int(y),session.canvas.w,session.canvas.h};
        }else{
            // AS4 also pads small planet frames to a multiple of eight. Shift
            // canvas coordinates back onto the original sensor in this case.
            for(auto& point:o.manualAPs){
                point.x=int(std::clamp<int64_t>(point.x+x,INT_MIN,INT_MAX));
                point.y=int(std::clamp<int64_t>(point.y+y,INT_MIN,INT_MAX));
            }
            session.notices.emplace_back("Canvas extends beyond the source. Review the translated AP overlay.");
        }
    }
    int width=o.roi.w?o.roi.w:info.w,height=o.roi.h?o.roi.h:info.h;
    if(session.anchorDivider){
        int side=std::min(width,height)/session.anchorDivider;
        if(side>=16){
            int64_t x=(width-side)/2+int64_t(session.anchorOffsetX),y=(height-side)/2+int64_t(session.anchorOffsetY);
            o.anchor={int(std::clamp<int64_t>(x,0,width-side)),int(std::clamp<int64_t>(y,0,height-side)),side,side};
            session.notices.emplace_back("Review the imported surface anchor overlay before stacking.");
        }
    }
    auto n=o.manualAPs.size();
    std::erase_if(o.manualAPs,[&](const AP& point){
        return point.x<0||point.x>=width||point.y<0||point.y>=height||point.size<8||point.size>1024;
    });
    if(n!=o.manualAPs.size())session.notices.emplace_back("Some AP centers were outside the input canvas.");
    if(!session.nativeCoordinates)o.manualAPMode=!o.manualAPs.empty();
    for(const auto& point:o.manualAPs){
        int half=point.size/2;
        if(point.x<half||point.y<half||point.x+half>=width||point.y+half>=height)o.apCloseToEdge=true;
    }
}

void writeAs4Session(const fs::path& path,const SerInfo& info,const Options& o,const Analysis* analysis){
    if(o.percentages.size()>4||o.counts.size()>4)throw std::runtime_error("AS4 sessions support at most four percentages and four frame counts");
    std::ostringstream file;
    file.imbue(std::locale::classic());
    file<<std::setprecision(9);
    file<<"<AutoStakkert>\r\nSession exported by SunMoonStack "<<version<<"\r\n\r\nFiles\r\n  file         "
        <<utf8(info.source.wstring())<<"\r\n\r\nSettings\r\n";
    auto write=[&](const std::string& key,const auto& value){file<<"  "<<std::left<<std::setw(64)<<key<<" "<<value<<"\r\n";};
    write("_as_version","4.0.13");write("_file_id",0);write("_frames_count",info.frames);
    write("_working_directory",utf8(info.source.parent_path().wstring())+"\\");
    write("_menu_advanced_store_settings",truth(o.saveSession));
    write("_menu_advanced_variable_transparency_recovery",truth(o.transparencyRecovery));
    write("_menu_advanced_ultra_smooth",truth(o.ultraSmooth));
    write("_menu_memory_usage_buffering",truth(o.trackingBuffer));
    write("_expand_active",o.clips?1:0);
    if(o.clips){
        write("_expand_min",o.clips->first);
        write("_expand_max",o.clips->last>=0?uint32_t(o.clips->last):info.frames-1);
        write("_expand_num_frames",o.clips->length);
        write("_expand_between",o.clips->interval);
    }
    write("_sms_sigma_clip",o.sigmaClip);write("_sms_sigma_passes",o.sigmaPasses);write("_sms_pre_gain",o.preGain);
    if(o.qualityEstimator==QualityEstimator::Horizontal)write("_sms_gradient","horizontal");
    if(o.rotationEndpoints){write("_sms_first_angle",o.rotationEndpoints->first);write("_sms_last_angle",o.rotationEndpoints->second);}
    write("_menu_color",o.colorOverride==0?"Grayscale":o.colorOverride==8?"RGGB":o.colorOverride==9?"GRBG":o.colorOverride==10?"GBRG":o.colorOverride==11?"BGGR":"Auto");
    write("_stabilization_type",o.target==Options::Target::Planet?"Planet":"Surface");
    write("_stabilization_surface_find_anchor",truth(o.autoAnchor));write("_stabilization_surface_expand",truth(o.expand));
    write("_stabilization_planet_dynamic",truth(o.planetCentroid));write("_stabilization_planet_threshold",int(std::round(o.planetThreshold*100)));
    write("_quality_type",o.qualityEstimator==QualityEstimator::Laplacian?"Laplace":"Gradient");
    write("_quality_auto",truth(o.noiseRobust==0));write("_quality_gradient_noise_robust",o.noiseRobust?o.noiseRobust:4);
    write("_quality_gradient_local",truth(o.localQuality));write("_status_num_cores",std::clamp(o.threads?o.threads:4,1,256));
    write("_reference_size_auto",truth(o.referenceMode==Options::ReferenceMode::Automatic));
    write("_reference_size_manual",truth(o.referenceMode==Options::ReferenceMode::Fixed));
    write("_reference_size_percentage",truth(o.referenceMode==Options::ReferenceMode::Percentage));
    write("_reference_num_frames",o.referenceFrames);write("_reference_midpoint_percentage",o.referenceCenterPercent);
    write("_reference_last_stack",truth(o.doubleReference));
    write("_limit_active",truth(o.first>0||o.last>=0));write("_limit_min",o.first);
    write("_limit_max",o.last>=0?uint32_t(o.last):info.frames-1);
    write("_menu_advanced_discard_worst",truth(o.keepBestPercent<100));write("_menu_advanced_discard_worst_ratio_to_keep",o.keepBestPercent/100);
    write("_menu_advanced_detect_abrupt_artifacts",truth(o.rejectAbrupt));
    write("_menu_advanced_brute_force",truth(o.exhaustiveSearch));
    write("_menu_image_calibration_row_noise",truth(o.rowNoise));write("_menu_image_calibration_column_noise",truth(o.columnNoise));
    write("_experimental_row_column_calibration_offset_percentile_sampling",o.backgroundPercentile);
    write("_menu_image_calibration_new_background",truth(o.backgroundValue>=0));
    write("_experimental_row_column_calibration_fixed_background_value",o.backgroundValue<0?10:o.backgroundValue);
    write("_experimental_rotation_enabled",truth(o.observerRotation.has_value()));
    if(o.observerRotation){
        const auto& geo=*o.observerRotation;
        write("_experimental_rotation_observer_latitude",geo.latitude);write("_experimental_rotation_object_altitude",geo.altitude);
        write("_experimental_rotation_object_azimuth",geo.azimuth);write("_experimental_rotation_recording_duration",geo.durationSeconds);
        write("_experimental_rotation_first_frame",geo.firstFrame);
        write("_experimental_rotation_last_frame",std::max(0,geo.lastFrame));
        write("_sms_reverse_field_rotation",truth(geo.reverse));
    }
    write("_menu_image_calibration_master_dark",utf8(o.dark.wstring()));
    write("_menu_image_calibration_master_flat",utf8(o.flat.wstring()));
    write("_menu_image_calibration_dead_pixel_map",utf8(o.defectMap.wstring()));
    write("_experimental_pre_processing_horizontal_blur_enabled",truth(o.blurHorizontal>0));
    write("_experimental_pre_processing_vertical_blur_enabled",truth(o.blurVertical>0));
    write("_experimental_pre_processing_horizontal_blur",o.blurHorizontal*3);
    write("_experimental_pre_processing_vertical_blur",o.blurVertical*3);
    write("_stack_type",o.outputTiff?"tif":o.outputPng?"png":"fit");
    write("_stack_tif_options",o.tiffCompression==TiffCompression::Lzw?"LZW":o.tiffCompression==TiffCompression::Zip?"ZIP":"Uncompressed");
    write("_stack_force_rgb",truth(o.forceRgb));write("_stack_rgb_align",truth(o.rgbAlign));
    write("_stack_normalize_stack",truth(o.normalizeTo>0));write("_stack_normalize_stack_percentage",int(std::round(o.normalizeTo*100)));
    write("_stack_normalize_stack_independant_rgb",truth(o.normalizeRgb));write("_stack_sharpened",truth(o.sharpenAmount>0||!o.sharpenFilter.empty()));
    write("_stack_sharpened_raw_blend",int(std::round(o.sharpRawBlend*100)));
    write("_stack_output_prefix",utf8(o.outputPrefix));write("_stack_save_in_folders",truth(o.outputSubfolders));
    for(size_t i=0;i<4;++i){
        auto suffix=std::to_string(i+1);
        write("_stack_frames_percentage_"+suffix,i<o.percentages.size()?o.percentages[i]:0);
        write("_stack_frames_num_"+suffix,i<o.counts.size()?o.counts[i]:0);
    }
    write("_advanced_drizzle_resample",o.drizzle==3?"Drizzle 3.0x":o.drizzle==1.5f?"Drizzle 1.5x":o.drizzle==2?"Resample 2.0x":"None");
    int width=o.roi.w?o.roi.w:info.w,height=o.roi.h?o.roi.h:info.h;
    write("_frameview_size_width",std::max(2,width/8));write("_frameview_size_height",std::max(2,height/8));
    write("_frameview_size_remember",truth(o.roi.w>0));
    write("_frameview_size_offset_x",o.roi.w?o.roi.x-(info.w-width)/2:0);
    write("_frameview_size_offset_y",o.roi.h?o.roi.y-(info.h-height)/2:0);
    auto anchor=analysis?analysis->anchor:o.anchor;
    if(anchor.w>=16&&anchor.h>=16){
        write("_frameview_anchor_offset_x",int64_t(anchor.x)+anchor.w/2-width/2);
        write("_frameview_anchor_offset_y",int64_t(anchor.y)+anchor.h/2-height/2);
        write("_frameview_anchor_size_divider",std::max(1,std::min(width,height)/std::min(anchor.w,anchor.h)));
    }
    write("_frameview_ap_size",o.apSize);write("_frameview_ap_min_bright",int(std::round(255*o.apMinBrightness)));
    write("_frameview_ap_close_to_edge",truth(o.apCloseToEdge));write("_frameview_ap_double_ap_grid",truth(o.multiScale));
    write("_frameview_ap_replace","True");
    write("_frameview_visualisation_draw_hist",truth(o.showHistogram));
    write("_frameview_visualisation_draw_aps",truth(o.showAlignmentPoints));
    write("_frameview_scaling_auto",truth(o.previewGain==0));
    write("_frameview_scaling_range",std::max(0,o.previewGain-1));
    write("_stack_filename_single_format",utf8(o.naming.file));
    write("_stack_filename_folder_format",utf8(o.naming.folderFile));
    write("_stack_filename_folder",utf8(o.naming.folder));
    write("_stack_filename_delimiter",utf8(o.naming.separator));
    write("_stack_filename_delimiter_only_non_empty",truth(o.naming.omitEmpty));
    for(size_t i=0;i<std::size(namingLabels);++i)write(namingLabels[i],utf8(o.naming.labels[i]));
    write("_sms_native_coordinates","True");write("_sms_reference_percent",o.referencePercent);
    write("_sms_sharpen_amount",o.sharpenAmount);write("_sms_planet_threshold",o.planetThreshold);
    write("_sms_sharpen_filter",utf8(o.sharpenFilter.wstring()));
    write("_sms_color_override",o.colorOverride);write("_sms_raw_cfa_drizzle",truth(o.rawCfaDrizzle));
    write("_sms_cubic_supersampling",truth(o.cubicSupersampling));write("_sms_drizzle",o.drizzle);write("_sms_pixfrac",o.pixfrac);
    if(o.drizzleKernel!=DrizzleKernel::Legacy){
        write("_sms_drizzle_kernel",std::string(drizzleKernelName(o.drizzleKernel)));
        write("_sms_drizzle_sigma",o.drizzleSigma);
        write("_sms_drizzle_quality_weights",truth(o.drizzleQualityWeights));
        write("_sms_drizzle_flux_normalize",truth(o.drizzleFluxNormalize));
        if(o.recenterBayer)write("_sms_drizzle_recenter","True");
        if(o.cfaRgbAlign)write("_sms_cfa_rgb_align","True");
    }
    write("_sms_normalize_to",o.normalizeTo);write("_sms_sharp_raw_blend",o.sharpRawBlend);
    write("_sms_step",o.step);write("_sms_max_frames",o.maxFrames);write("_sms_reference_index",o.referenceIndex);
    write("_sms_search_radius",o.searchRadius);write("_sms_ap_min_contrast",o.apMinContrast);write("_sms_ap_min_brightness",o.apMinBrightness);
    write("_sms_ap_min_center_brightness",o.apMinCenterBrightness);
    write("_sms_local",truth(o.local));write("_sms_invert_endian",truth(o.invertEndian));write("_sms_coupled_subpixel",truth(o.coupledSubpixel));
    write("_sms_auto_rotation",truth(o.autoRotation));write("_sms_rotation_rate",o.rotationRate);write("_sms_max_rotation",o.maxRotation);
    write("_sms_fps",o.fps);write("_sms_coverage",truth(o.saveCoverage));write("_sms_manual_ap",truth(o.manualAPMode||analysis));
    std::ostringstream excluded;
    for(auto index:o.excluded)excluded<<index<<" ";
    write("_sms_excluded",excluded.str());
    write("_sms_method",o.method==Options::Method::Speckle?"speckle":o.method==Options::Method::Fourier?"fourier":"lucky");
    write("_sms_speckle_strength",o.speckleStrength);write("_sms_speckle_cutoff",o.speckleCutoff);write("_sms_speckle_gain",o.speckleMaxGain);
    write("_sms_fourier_power",o.fourierPower);write("_sms_fourier_strength",o.fourierStrength);write("_sms_chroma_prefilter",o.chromaPrefilter);
    write("_sms_linear",truth(o.resampling==Resampling::Linear));write("_sms_crop_valid",truth(o.cropValid));
    write("_sms_expand",truth(o.expand));write("_sms_output_tiff",truth(o.outputTiff));
    write("_sms_output_png",truth(o.outputPng));write("_sms_output_fits",truth(o.outputFits));
    auto rect=[](const Rect& r){return std::to_string(r.x)+" "+std::to_string(r.y)+" "+std::to_string(r.w)+" "+std::to_string(r.h);};
    write("_sms_roi",rect(o.roi));write("_sms_anchor",rect(analysis?analysis->anchor:o.anchor));
    file<<"\r\nAlignment Points\r\n";
    const auto& points=analysis?analysis->aps:o.manualAPs;
    for(const auto& point:points)file<<"  ap "<<point.size<<" "<<point.x<<" "<<point.y<<"\r\n";
    file<<"\r\nFooter\r\n</AutoStakkert>\r\n";
    auto data=file.str();
    HANDLE output=CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(output==INVALID_HANDLE_VALUE)throw std::runtime_error("AS4 session output exists or cannot be created");
    DWORD written=0;
    bool success=WriteFile(output,data.data(),DWORD(data.size()),&written,nullptr)&&written==data.size();
    CloseHandle(output);
    if(!success){DeleteFileW(path.c_str());throw std::runtime_error("Cannot write AS4 session");}
}
}

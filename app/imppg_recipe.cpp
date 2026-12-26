#include "imppg_recipe.h"
#include "native_filters.h"
#include "preview_service.h"
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QXmlStreamReader>
extern "C" {
#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"
}

namespace {
struct Settings {
    Params normal,rl;QVector<Params> masks;
    QJsonArray points{QJsonArray{0,0},QJsonArray{1,1}};
    double gamma=1;bool smooth=false;
};
Settings loadXml(const QString& path){
    QFile file(path);
    if(!file.open(QIODevice::ReadOnly)||file.size()>8*1024*1024)throw std::runtime_error("无法读取 ImPPG XML 设置");
    QXmlStreamReader xml(&file);Settings settings;
    if(!xml.readNextStartElement()||xml.name()!=u"imppg")throw std::runtime_error("文件缺少 imppg 根元素");
    while(!xml.atEnd()){
        xml.readNext();if(!xml.isStartElement())continue;
        const auto name=xml.name().toString();const auto attrs=xml.attributes();
        auto a=[&](const char* key,QString fallback=QString()){return attrs.hasAttribute(key)?attrs.value(key).toString():fallback;};
        if(name=="normalization"&&a("enabled")=="true")settings.normal={{"low",a("min","0")},{"high",a("max","1")}};
        else if(name=="lucy-richardson")settings.rl={{"sigma",a("sigma","1.3")},{"iterations",a("iterations","0")},{"deringing",a("deringing")=="true"?"启用":"关闭"}};
        else if(name=="unsharp_mask")settings.masks<<Params{{"adaptive",a("adaptive","false")},{"sigma",a("sigma","1.5")},{"min",a("amount_min","1")},{"max",a("amount_max","1")},{"amount",a("amount_max","1")},{"threshold",a("amount_threshold",".25")},{"width",a("amount_width",".1")}};
        else if(name=="tone_curve"){
            bool gamma=a("is_gamma")=="true";settings.smooth=a("smooth")=="true";
            if(gamma){bool ok;settings.gamma=a("gamma","1").toDouble(&ok);if(!ok||!(settings.gamma>0))throw std::runtime_error("无效的 XML 伽马参数");}
            const auto values=xml.readElementText().split(';',Qt::SkipEmptyParts);
            if(!gamma){settings.points={};if(values.size()<4||values.size()%2)throw std::runtime_error("XML 曲线点数无效");
                for(int i=0;i<values.size();i+=2){bool xok,yok;double x=values[i].toDouble(&xok),y=values[i+1].toDouble(&yok);
                    if(!xok||!yok)throw std::runtime_error("XML 曲线坐标无效");settings.points.append(QJsonArray{x,y});}}
        }else if(name!="normalization"&&name!="unsharp_mask_list")throw std::runtime_error(("不支持的 ImPPG 设置项 "+name).toStdString());
    }
    if(xml.hasError())throw std::runtime_error(xml.errorString().toStdString());return settings;
}
sms::Image apply(sms::Image image,const Settings& s){
    if(!s.normal.isEmpty())image=nativeFilter(std::move(image),"imppg-normal",s.normal);
    if(!s.rl.isEmpty())image=nativeFilter(std::move(image),"imppg-rl",s.rl);
    for(const auto& mask:s.masks)image=nativeFilter(std::move(image),mask.value("adaptive")=="true"?"imppg-usm":"imppg-fixed-usm",mask);
    if(s.gamma!=1){for(auto& v:image.p)v=float(std::pow(std::max(0.f,v),1/s.gamma));return image;}
    return nativeFilter(std::move(image),"imppg-points",{{"curve-points",QString::fromUtf8(QJsonDocument(s.points).toJson(QJsonDocument::Compact))},{"smooth",s.smooth?"1":"0"}});
}
sms::Image plane(const sms::Image& im,int c){
    if(im.c!=3)throw std::runtime_error("分通道处理需要 RGB 图像");
    sms::Image result(im.w,im.h);for(size_t i=0;i<result.p.size();++i)result.p[i]=im.p[i*3+c];return result;
}
struct Script {const sms::Image& input;QString source;sms::Image result;};
Script& job(lua_State* L){return **reinterpret_cast<Script**>(lua_getextraspace(L));}
const char* imageTag="PlanetProcessing.Image";
sms::Image& argImage(lua_State* L,int index){return *static_cast<sms::Image*>(luaL_checkudata(L,index,imageTag));}
int push(lua_State* L,sms::Image image){
    new(lua_newuserdatauv(L,sizeof(sms::Image),0))sms::Image(std::move(image));luaL_setmetatable(L,imageTag);return 1;
}
sms::Image load(lua_State* L,int i){
    QString file=QString::fromUtf8(luaL_checkstring(L,i));
    return file==job(L).source||file=="PP_INPUT"?job(L).input:sms::readImage(file.toStdWString());
}
template<int (*F)(lua_State*)> int checked(lua_State* L){
    try{return F(L);}catch(const std::exception& e){lua_pushstring(L,e.what());}
    return lua_error(L);
}
int loadImage(lua_State* L){return push(L,load(L,1));}
int split(lua_State* L){const auto image=load(L,1);for(int c=0;c<3;++c)push(L,plane(image,c));return 3;}
int combine(lua_State* L){
    const auto& first=argImage(L,1);sms::Image result(first.w,first.h,3);
    for(int c=0;c<3;++c){const auto& channel=argImage(L,c+1);
        if(channel.c!=1||channel.w!=first.w||channel.h!=first.h)throw std::runtime_error("合成通道的尺寸不一致");
        for(size_t i=0;i<channel.p.size();++i)result.p[i*3+c]=channel.p[i];}
    return push(L,std::move(result));
}
int multiply(lua_State* L){
    const auto f=luaL_checknumber(L,2);for(auto& v:argImage(L,1).p)v*=float(f);return 0;
}
int awb(lua_State* L){auto& im=argImage(L,1);im=nativeFilter(std::move(im),"imppg-awb",{});return 0;}
int alignRgb(lua_State* L){sms::alignRGB(argImage(L,1));return 0;}
int save(lua_State* L){
    if(QString::fromUtf8(luaL_checkstring(L,2))!="PP_OUTPUT")throw std::runtime_error("图像脚本须将预览或处理结果保存到 PP_OUTPUT");
    job(L).result=argImage(L,1);return 0;
}
int loadSettings(lua_State* L){luaL_checkstring(L,1);lua_settop(L,1);return 1;}
int process(lua_State* L){return push(L,apply(argImage(L,1),loadXml(QString::fromUtf8(luaL_checkstring(L,2)))));}
int processFile(lua_State* L){
    if(QString::fromUtf8(luaL_checkstring(L,3))!="PP_OUTPUT")throw std::runtime_error("输出需使用 PP_OUTPUT");
    job(L).result=apply(load(L,1),loadXml(QString::fromUtf8(luaL_checkstring(L,2))));return 0;
}
sms::Image script(const sms::Image& input,const QString& path,const QString& source){
    QFile file(path);if(!file.open(QIODevice::ReadOnly)||file.size()>16*1024*1024)throw std::runtime_error("无法读取 Lua 脚本");
    Script job{input,source.isEmpty()?QString("PP_INPUT"):source,{}};
    std::unique_ptr<lua_State,decltype(&lua_close)> state(luaL_newstate(),lua_close);auto* L=state.get();
    if(!L)throw std::runtime_error("无法创建 Lua 环境");*reinterpret_cast<Script**>(lua_getextraspace(L))=&job;
    for(const auto& lib:std::array<std::pair<const char*,lua_CFunction>,5>{{{"_G",luaopen_base},{"math",luaopen_math},{"table",luaopen_table},{"string",luaopen_string},{"utf8",luaopen_utf8}}}){
        luaL_requiref(L,lib.first,lib.second,1);lua_pop(L,1);
    }
    if(previewCancelFlag)lua_sethook(L,[](lua_State* state,lua_Debug*){
        if(previewCancelled())luaL_error(state,"Preview cancelled");
    },LUA_MASKCOUNT,4096);
    luaL_newmetatable(L,imageTag);
    lua_pushliteral(L,"ImPPG image");lua_setfield(L,-2,"__metatable");
    lua_pushcfunction(L,[](lua_State* L){std::destroy_at(&argImage(L,1));return 0;});lua_setfield(L,-2,"__gc");
    lua_newtable(L);const luaL_Reg methods[]={{"save",checked<save>},{"multiply",checked<multiply>},{"awb",checked<awb>},{"align_rgb",checked<alignRgb>},{nullptr,nullptr}};
    luaL_setfuncs(L,methods,0);lua_setfield(L,-2,"__index");lua_pop(L,1);
    const luaL_Reg api[]={{"load_image",checked<loadImage>},{"load_image_split_rgb",checked<split>},{"combine_rgb",checked<combine>},
        {"load_settings",checked<loadSettings>},{"process_image",checked<process>},{"process_image_file",checked<processFile>},{nullptr,nullptr}};
    luaL_newlib(L,api);lua_pushinteger(L,1);lua_setfield(L,-2,"TIFF_32F");lua_setglobal(L,"imppg");
    lua_pushstring(L,job.source.toUtf8().constData());lua_setglobal(L,"PP_INPUT");lua_pushliteral(L,"PP_OUTPUT");lua_setglobal(L,"PP_OUTPUT");
    const auto bytes=file.readAll();if(luaL_loadbufferx(L,bytes.constData(),bytes.size(),"ImPPG","t")||lua_pcall(L,0,1,0))throw std::runtime_error(lua_tostring(L,-1)?lua_tostring(L,-1):"Lua 脚本执行失败");
    if(auto* result=static_cast<sms::Image*>(luaL_testudata(L,-1,imageTag)))return *result;
    if(job.result.empty())throw std::runtime_error("脚本需返回图像或写入 PP_OUTPUT");return std::move(job.result);
}
}
sms::Image imppgRecipe(sms::Image image,const QString& operation,const Params& p){
    if(operation=="imppg-channel-settings"){
        for(int c=0;c<3;++c){const auto path=p.value(QStringList{"r","g","b"}[c]);if(path.isEmpty())continue;
            auto channel=apply(plane(image,c),loadXml(path));for(size_t i=0;i<channel.p.size();++i)image.p[i*3+c]=channel.p[i];}
        return image;
    }
    const auto path=p.value("preset");
    if(QFileInfo(path).suffix().compare("lua",Qt::CaseInsensitive)==0)return script(image,path,p.value("source-file"));
    return apply(std::move(image),loadXml(path));
}

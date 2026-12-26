#include "tool_icon_registry.h"
#include "tool_artwork.h"
#include "workspace_paths.h"
#include "catalog.h"
#include <QtGui>
#include <QApplication>
#include <QTextBoundaryFinder>

int iconGraphemes(const QString& text){
    QTextBoundaryFinder finder(QTextBoundaryFinder::Grapheme,text);
    int count=0;
    while(finder.toNextBoundary()>=0)++count;
    return count;
}

namespace {
static QString colorFor(const Tool& t) {
    if(t.group=="素材与标定") return "#68c7b8";
    if(t.group=="图像几何") return "#7eb2e8";
    if(t.group=="分析与叠加") return "#88a4f0";
    if(t.group=="锐化与降噪") return "#b896ec";
    if(t.group=="亮度与背景") return "#e0ba72";
    if(t.group=="颜色与通道") return "#e28fa7";
    if(t.group=="图像分析与测量") return "#77cca0";
    if(t.group=="行星测量与自转") return "#e39d6c";
    if(t.group=="时间序列") return "#d6b274";
    if(t.group=="观测与天体图鉴") return "#7bc9df";
    if(t.group=="脚本") return "#a3c979";
    if(t.group=="容器") return "#98adc7";
    return "#c19ede";
}
bool validFileName(const QString& name){
    static const QRegularExpression png(R"(\A[a-f0-9]{64}\.png\z)");
    return png.match(name).hasMatch();
}
bool validSpec(const QVariantMap& s){
    if(s.isEmpty())return true;
    for(auto key:{"bgColor","borderColor","textColor"}){
        const auto hex=s.value(key).toString();
        if(!hex.isEmpty()&&(!hex.startsWith('#')||hex.size()!=7||!QColor::isValidColorName(hex)))return false;
    }
    if(s.value("mode")=="image")
        return validFileName(s.value("imageFile").toString())&&
            QStringList{"cover","contain"}.contains(s.value("fit","cover").toString());
    const auto text=s.value("text").toString();
    const auto scale=s.value("fontScale",1.).toDouble();
    return s.value("mode")=="text"&&!text.trimmed().isEmpty()&&text.size()<=128&&iconGraphemes(text)<=4&&
        !text.contains(QChar::LineFeed)&&scale>=.6&&scale<=1.6;
}
QString fileNameFor(const QByteArray& bytes){
    return QString::fromLatin1(QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex())+".png";
}
bool validPng(const QByteArray& bytes,const QString& name){
    if(bytes.isEmpty()||bytes.size()>128*1024||fileNameFor(bytes)!=name)return false;
    QBuffer buffer;buffer.setData(bytes);buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer,"png");
    const auto size=reader.size();
    return !size.isEmpty()&&size.width()<=128&&size.height()<=128&&!reader.read().isNull();
}

// Paint in a logical 48 px square. Qt can request the same icon at arbitrary DPR.
class GlyphEngine final : public QIconEngine {
    QString label,defaultId;
    QColor background,border,ink;
    QImage image;
    bool frame,cover,night;
    double factor;
public:
    GlyphEngine(const Tool& tool,const QVariantMap& s,const QImage& image):image(image){
        auto color=[&](const char* key,QColor fallback){
            const QColor c(s.value(key).toString());return c.isValid()?c:fallback;
        };
        const auto panel=QApplication::palette().color(QPalette::Window);
        night=panel.red()>panel.blue()*2&&panel.lightness()<80;
        if(s.isEmpty()&&image.isNull())defaultId=tool.id;
        label=s.value("text",tool.mark).toString();
        border=color("borderColor",night?QColor("#dd6464"):QColor(colorFor(tool)));
        background=color("bgColor",night?panel:QColor("#243043"));ink=color("textColor",border);
        frame=s.value("frame",true).toBool();cover=s.value("fit","cover")=="cover";
        factor=s.value("fontScale",1.).toDouble();
    }
    QIconEngine* clone() const override {return new GlyphEngine(*this);}
    void paint(QPainter* p,const QRect& r,QIcon::Mode mode,QIcon::State) override{
        p->save();
        const double z=std::min(r.width(),r.height())/48.;
        p->translate(r.x()+r.width()*.5-24*z,r.y()+r.height()*.5-24*z);
        p->scale(z,z);
        p->setRenderHints(QPainter::Antialiasing|QPainter::SmoothPixmapTransform|QPainter::TextAntialiasing);
        if(mode==QIcon::Disabled)p->setOpacity(p->opacity()*.48);
        if(!defaultId.isEmpty()&&paintToolArtwork(*p,defaultId,border,night)){
            p->restore();return;
        }
        if(frame||image.isNull()){
            p->setPen(QPen(border,1.6));p->setBrush(background);
            p->drawRoundedRect(QRectF(2,2,44,44),10,10);
        }
        if(!image.isNull()){
            const QRectF box=frame?QRectF(6,6,36,36):QRectF(0,0,48,48);
            QPainterPath clip;clip.addRoundedRect(box,frame?6:9,frame?6:9);p->setClipPath(clip);
            const auto extent=QSizeF(image.size()).scaled(box.size(),cover?Qt::KeepAspectRatioByExpanding:Qt::KeepAspectRatio);
            QRectF dest(QPointF(),extent);dest.moveCenter(box.center());
            p->drawImage(dest,image);
        }else{
            const auto count=iconGraphemes(label);
            QFont f("Segoe UI");f.setWeight(QFont::DemiBold);
            f.setPixelSize(qRound((count==1?27:count==2?20:14)*factor));
            const auto bounds=QFontMetricsF(f).boundingRect(label);
            const auto fit=std::min({1.,38./qMax(1.,bounds.width()),37./qMax(1.,bounds.height())});
            p->translate(24,24);p->scale(fit,fit);
            p->setPen(ink);p->setFont(f);p->drawText(-bounds.center(),label);
        }
        p->restore();
    }
    QPixmap pixmap(const QSize& size,QIcon::Mode m,QIcon::State s) override{return scaledPixmap(size,m,s,1);}
    QPixmap scaledPixmap(const QSize& size,QIcon::Mode m,QIcon::State s,qreal scale) override{
        QPixmap px(size*scale);px.fill(Qt::transparent);px.setDevicePixelRatio(scale);
        QPainter p(&px);paint(&p,QRect(QPoint(),size),m,s);return px;
    }
};
}

ToolIconRegistry::ToolIconRegistry(const QString& root,QObject* parent)
    :QObject(parent),directory(QDir(root).filePath("custom_icons")),path(QDir(root).filePath("custom_icons.json")){
    QFile file(path);
    if(!file.open(QIODevice::ReadOnly)||file.size()>2*1024*1024)return;
    const auto data=QJsonDocument::fromJson(file.readAll()).object();
    if(data["version"].toInt()!=1)return;
    const auto records=data["tools"].toObject();
    for(auto it=records.begin();it!=records.end();++it){
        const auto spec=it.value().toObject().toVariantMap();
        if(!spec.isEmpty()&&validSpec(spec))tools[it.key()]=spec;
    }
}
QImage ToolIconRegistry::readImage(const QString& path,QString& error){
    QImageReader reader(path);reader.setAutoTransform(true);
    const auto size=reader.size();
    if(size.isEmpty()||qint64(size.width())*size.height()>32*1024*1024||QFileInfo(path).size()>32*1024*1024){
        error="请选择可读取的图片，文件不超过 32 MiB，像素总数不超过 3355 万。";return {};
    }
    if(reader.supportsOption(QImageIOHandler::ScaledSize)&&(size.width()>128||size.height()>128))
        reader.setScaledSize(size.scaled(128,128,Qt::KeepAspectRatio).expandedTo({1,1}));
    auto image=reader.read();
    if(image.isNull()){error="无法解码此图片，请尝试 PNG 格式。";return {};}
    image.setDevicePixelRatio(1);
    if(image.width()>128||image.height()>128)
        image=image.scaled(128,128,Qt::KeepAspectRatio,Qt::SmoothTransformation);
    return image.convertToFormat(QImage::Format_ARGB32);
}
QVariantMap ToolIconRegistry::importImage(const QImage& image,QString& error) const{
    QBuffer buffer;buffer.open(QIODevice::WriteOnly);
    if(image.isNull()||image.width()>128||image.height()>128||!image.save(&buffer,"PNG")){
        error="无法生成图标图片。";return {};
    }
    const auto name=fileNameFor(buffer.data());
    if(!writeWorkspaceFile(QDir(directory).filePath(name),buffer.data(),error))return {};
    return {{"mode","image"},{"imageFile",name}};
}
QByteArray ToolIconRegistry::imageBytes(const QString& name) const{
    if(!validFileName(name))return {};
    QFile file(QDir(directory).filePath(name));
    if(!file.open(QIODevice::ReadOnly)||file.size()>128*1024)return {};
    const auto bytes=file.readAll();
    return validPng(bytes,name)?bytes:QByteArray();
}
QVariantMap ToolIconRegistry::portable(const QVariantMap& spec) const{
    auto result=spec;
    if(spec.value("mode")=="image"){
        const auto bytes=imageBytes(spec["imageFile"].toString());
        if(!bytes.isEmpty())result["imageData"]=QString::fromLatin1(bytes.toBase64());
    }
    return result;
}
QVariantMap ToolIconRegistry::restore(QVariantMap spec) const{
    if(!validSpec(spec))return {};
    const auto encoded=spec.take("imageData").toString();
    if(spec.value("mode")=="image"){
        const auto name=spec["imageFile"].toString();
        if(imageBytes(name).isEmpty()){
            if(encoded.size()>180000)return {};
            const auto bytes=QByteArray::fromBase64(encoded.toLatin1(),QByteArray::AbortOnBase64DecodingErrors);
            QString error;
            if(!validPng(bytes,name)||!writeWorkspaceFile(QDir(directory).filePath(name),bytes,error))return {};
        }
    }
    return spec;
}
bool ToolIconRegistry::commit(const QVariantMap& next,const QString& id,QString& error){
    QJsonObject data{{"version",1},{"tools",QJsonObject::fromVariantMap(next)}};
    if(!writeWorkspaceFile(path,QJsonDocument(data).toJson(),error))return false;
    // Instance keys include their own spec and must survive a global reset.
    if(id.isEmpty()){
        for(auto it=tools.cbegin();it!=tools.cend();++it)cache.remove(it.key());
    }else cache.remove(id);
    tools=next;
    emit iconsChanged(id);return true;
}
bool ToolIconRegistry::setToolSpec(const QString& id,const QVariantMap& spec,QString& error){
    if(!findTool(id)||!validSpec(spec)||(spec.value("mode")=="image"&&imageBytes(spec.value("imageFile").toString()).isEmpty())){
        error="图标无效，请检查图片或输入 1 到 4 个字符。";return false;
    }
    auto next=tools;
    if(spec.isEmpty())next.remove(id);else next[id]=spec;
    return commit(next,id,error);
}
bool ToolIconRegistry::resetAll(QString& error){return commit({},QString(),error);}
void ToolIconRegistry::refreshTheme(){cache.clear();emit iconsChanged({});}
QIcon ToolIconRegistry::preview(const Tool& tool,const QVariantMap& spec,const QImage& pending) const{
    QImage image=pending;
    if(spec["mode"]=="image"&&image.isNull()){
        image=QImage::fromData(imageBytes(spec["imageFile"].toString()),"PNG");
        if(image.isNull())return {};
    }
    return QIcon(new GlyphEngine(tool,spec,image));
}
QIcon ToolIconRegistry::render(const Tool& tool,const QVariantMap& instance) const{
    if(!instance.isEmpty()){
        const auto key=tool.id+"/"+QString::fromUtf8(QJsonDocument::fromVariant(instance).toJson(QJsonDocument::Compact));
        if(cache.contains(key))return cache.value(key);
        auto result=preview(tool,instance);
        if(!result.isNull()){cache.insert(key,result);return result;}
    }
    if(!cache.contains(tool.id)){
        auto result=preview(tool,specFor(tool.id));
        cache.insert(tool.id,result.isNull()?preview(tool,{}):result);
    }
    return cache.value(tool.id);
}

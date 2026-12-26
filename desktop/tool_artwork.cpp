#include "tool_artwork.h"
#include <QPainter>
#include <QPainterPath>
#include <QPolygonF>
#include <array>
#include <cmath>

namespace {
// The common 24-unit grid keeps small tree icons and desktop icons in proportion.
// Shape carries the meaning, including when the night palette removes hue.
class Artwork {
    QPainter& p;
    QColor a,white,dim,base,red,green,blue,gold;
    void stroke(QColor c,double w=1.65){
        p.setPen(QPen(c,w,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));p.setBrush(Qt::NoBrush);
    }
    void line(double x,double y,double u,double v,QColor c,double w=1.65){
        stroke(c,w);p.drawLine(QPointF(x,y),QPointF(u,v));
    }
    void path(std::initializer_list<QPointF> pts,QColor c,double w=1.65){
        stroke(c,w);p.drawPolyline(pts.begin(),int(pts.size()));
    }
    void fill(std::initializer_list<QPointF> pts,QColor c){
        p.setPen(Qt::NoPen);p.setBrush(c);p.drawPolygon(pts.begin(),int(pts.size()));
    }
    void dot(double x,double y,double r,QColor c){
        p.setPen(Qt::NoPen);p.setBrush(c);p.drawEllipse(QPointF(x,y),r,r);
    }
    void ring(double x,double y,double r,QColor c,double w=1.65){
        stroke(c,w);p.drawEllipse(QPointF(x,y),r,r);
    }
    void arc(double x,double y,double r,double start,double angle,QColor c,double w=1.65){
        stroke(c,w);p.drawArc(QRectF(x-r,y-r,r*2,r*2),qRound(start*16),qRound(angle*16));
    }
    void box(double x,double y,double w,double h,QColor c,double radius=1.4,double width=1.55){
        stroke(c,width);p.drawRoundedRect(QRectF(x,y,w,h),radius,radius);
    }
    void curve(QPointF from,QPointF c1,QPointF c2,QPointF to,QColor c,double w=1.7){
        QPainterPath shape(from);shape.cubicTo(c1,c2,to);stroke(c,w);p.drawPath(shape);
    }
    void plus(double x,double y,double r,QColor c){
        line(x-r,y,x+r,y,c);line(x,y-r,x,y+r,c);
    }
    void arrow(double x,double y,double u,double v,QColor c,double size=2.6){
        const double dir=std::atan2(v-y,u-x);
        line(x,y,u,v,c);
        for(double delta:{-.77,.77})line(u,v,u-size*std::cos(dir+delta),v-size*std::sin(dir+delta),c);
    }
    void brackets(double x=12,double y=12,double r=7){
        for(int sx:{-1,1})for(int sy:{-1,1})
            path({{x+sx*(r-3),y+sy*r},{x+sx*r,y+sy*r},{x+sx*r,y+sy*(r-3)}},a);
    }
    void check(double x,double y){
        path({{x-3,y},{x-1,y+2.3},{x+3.8,y-3.1}},base,4);
        path({{x-3,y},{x-1,y+2.3},{x+3.8,y-3.1}},white,2);
    }
    void stack(double y,int layers=3){
        fill({{4.1,y},{12,y-3.7},{19.9,y},{12,y+3.7}},a);
        for(int k=1;k<layers;++k){
            const double h=y+3.6*k;
            path({{4.5,h},{12,h+3.5},{19.5,h}},k==1?white:a);
        }
    }
    void play(){
        dot(17.6,17.5,5.6,base);
        fill({{15.7,13.35},{21.55,17.5},{15.7,21.4}},white);
    }
    void sun(double x=12,double y=12,double r=4.6){
        dot(x,y,r,gold);
        for(int i=0;i<8;++i){
            const double u=std::cos(i*.7853981634),v=std::sin(i*.7853981634);
            line(x+u*(r+1.7),y+v*(r+1.7),x+u*(r+3.2),y+v*(r+3.2),a,1.5);
        }
    }
    void globe(double x=12,double y=12,double r=7.35){
        ring(x,y,r,a);
        stroke(white,1.35);p.drawEllipse(QPointF(x,y),r*.43,r);
        line(x-r,y,x+r,y,a,1.35);
    }
    void turn(){
        arc(12,12,7.5,18,279,a,1.8);
        path({{11,15.6},{15.4,18.7},{11.7,21}},a);
    }
    void planet(double x=12,double y=12,double r=5){
        dot(x,y,r,a);
        line(x-r*.82,y-r*.25,x+r*.82,y-r*.25,base,1.35);
        line(x-r*.7,y+r*.32,x+r*.7,y+r*.32,base,1.2);
        dot(x+r*.34,y+r*.32,r*.21,white);
    }
    void matrix(int count,bool mosaic=false){
        double s=16./count;
        for(int j=0;j<count;++j)for(int i=0;i<count;++i){
            const auto c=mosaic?((i+j)%2?green:i%2?blue:red):i==count/2&&j==count/2?white:a;
            p.fillRect(QRectF(4.55+i*s,4.55+j*s,s-1.1,s-1.1),c);
        }
    }
    void chart(){
        path({{4.5,5},{4.5,19.5},{19.5,19.5}},dim,1.45);
    }
    void histogram(bool level=false){
        const double h[]={3,8,12,6,9,4};
        for(int i=0;i<6;++i)line(5+i*2.8,17,5+i*2.8,17-h[i],i==2?white:a,1.9);
        if(level)path({{5,20},{11,20},{19,20}},white,1.5);
    }
    void wave(double y,double h,QColor c){
        curve({4,y},{7,y-h*1.6},{9,y-h*1.6},{12,y},c,1.9);
        curve({12,y},{15,y+h*1.6},{17,y+h*1.6},{20,y},c,1.9);
    }
    void rgb(double x=12,double y=12,double r=4.1){
        ring(x,y-r*.82,r,red,1.95);
        ring(x-r*.85,y+r*.63,r,green,1.95);
        ring(x+r*.85,y+r*.63,r,blue,1.95);
    }
    void split(){
        dot(12,12,7.5,dim);
        p.setPen(Qt::NoPen);p.setBrush(white);p.drawPie(QRectF(4.5,4.5,15,15),90*16,180*16);
        ring(12,12,7.5,a,1.3);
    }
    void film(){
        box(4.5,5.4,15,13.2,a);
        for(double x:{7.,10.4,13.8,17.2})for(double y:{7.7,16.3})dot(x,y,.8,a);
    }
    void brightness(){
        for(int i=0;i<3;++i){
            const double x=6+i*6,y=std::array{13.,8.,15.}[i];
            line(x,5,x,19,i==1?white:a);
            dot(x,y,2.9,base);dot(x,y,2.05,i==1?white:a);
        }
    }
    void map(){
        box(4,6,16,12,a);
        for(double x:{9.2,14.8})line(x,6,x,18,dim,1.25);
        line(4,12,20,12,white,1.35);
    }
    void pin(double x,double y,QColor c){dot(x,y,2.45,base);dot(x,y,1.55,c);}
    bool draw(const QString& id);
    bool drawGeometry(const QString& id);
    bool drawStacking(const QString& id);
    bool drawDetail(const QString& id);
    bool drawTone(const QString& id);
    bool drawPlanet(const QString& id);
public:
    Artwork(QPainter& p,QColor accent,bool night):p(p),a(accent){
        white=night?QColor("#ff9a85"):QColor("#f1f7ff");dim=night?QColor("#9e3c39"):accent.darker(145);
        base=night?QColor("#210b0b"):QColor("#162435");
        red=night?white:QColor("#ff7e82");green=night?a:QColor("#60e6b0");
        blue=night?dim:QColor("#80bcff");gold=night?white:QColor("#ffc358");
    }
    bool paint(const QString& id){
        p.save();p.scale(2,2);
        QLinearGradient g(0,1,0,23);g.setColorAt(0,base.lighter(155));g.setColorAt(1,base.darker(112));
        p.setBrush(g);p.setPen(QPen(dim,1.1));
        p.drawRoundedRect(QRectF(1,1,22,22),5.4,5.4);
        const bool found=draw(id);p.restore();return found;
    }
};

bool Artwork::draw(const QString& id){
    // Workflows share a play corner. Their main symbol also appears on the respective process.
    if(id=="image-container"){
        path({{4,14},{4,5},{16,5}},dim);
        box(7,8,13,11,a);dot(16.4,11.4,1.45,gold);
        fill({{7.6,17.9},{11,12},{14.8,16.1},{17.2,14.6},{19.4,18}},white);
    }else if(id=="process-container"){
        path({{6,6},{17.5,6},{17.5,12},{6,12},{6,18},{16,18}},a,1.65);
        for(double y:{6.,12.,18.})pin(6,y,white);
        fill({{15,14.7},{20,18},{15,21.3}},white);
    }else if(id=="script-as4"){
        stack(8);dot(12,8,1.55,base);play();
    }else if(id=="script-solar-timelapse"){
        sun(10.8,10.8,4.4);play();
    }else if(id=="script-derotation"){
        globe(10.5,10.5,6.3);arc(10.5,10.5,9,185,63,a);play();
    }else if(id=="script-preprocess"){
        fill({{3.5,5},{19.5,5},{13.3,12.7},{13.3,16},{9.5,19},{9.5,12.7}},a);
        line(8,7.6,15,7.6,base);play();
    }else if(id=="imppg-original"){
        path({{8,6},{4,11},{8,16}},a);path({{15,6},{19,11},{16,14}},a);
        line(13,5,9,18,white,1.55);play();
    }else if(id=="wj-macro"){
        box(5,4,13,16,a,2);line(8,8,15,8,white);line(8,12,12,12,a);play();
    }else if(id=="layer-recipe"){
        stack(8);line(9,8,15,8,base,1.4);pin(13,8,white);
    }else if(id=="segment-plan"){
        film();line(12,4,12,20,white,1.85);line(7,12,9,12,white);line(15,12,17,12,white);
    }else if(id=="range"){
        path({{8,5},{5,5},{5,19},{8,19}},white);path({{16,5},{19,5},{19,19},{16,19}},white);
        fill({{10,8},{15,12},{10,16}},a);
    }else if(id=="segment-export"){
        film();dot(16,15,4.8,base);arrow(12,15,20,15,white,3.5);
    }else if(id=="extract-frame"){
        film();box(9,9.8,6,4.4,white,.5);
    }else if(id=="animate"){
        ring(12,12,7.5,a);fill({{10,7.6},{16.6,12},{10,16.4}},white);
    }else if(id=="temporal"){
        box(4,4,12,12,dim);box(7.5,7.5,12,12,a);
        path({{10,14},{12,12},{14.5,15},{17,11}},white);
    }else if(id=="solar-screen"){
        sun(10.7,10.7,4);check(16,16);
    }else if(id=="solar-transit-search"){
        dot(12,12,7.8,gold);line(4,16,20,8,base,1.2);dot(14,11,2.4,base);
        ring(14,11,2.45,white,1);
    }else if(id=="dark"){
        dot(11,12,7.4,a);dot(14.2,9,6.6,base);plus(17,8,2,white);dot(16,14,1,white);
    }else if(id=="flat"){
        box(4.5,4.5,15,15,a);dot(12,12,4.9,white);
    }else if(id=="convert"){
        box(4,4,12,16,a);line(8,8,12,8,a);line(8,12,12,12,a);
        path({{12,16},{20,16},{17,13}},gold);line(20,16,17,19,gold);
    }else if(id=="hotpixels"){
        matrix(3);dot(12,12,3.1,base);dot(12,12,1.95,red);
    }else if(id=="calibrate"){
        box(4,5,16,14,a);line(8,9,15,9,white);line(8,14,12,14,white);check(16.5,16);
    }else if(id=="planet-screen"||id=="pipp-original"){
        brackets();dot(11.6,11,4.3,a);check(16,16);
    }else if(id=="debayer"){
        matrix(3,true);
    }else if(id=="banding"||id=="as4-banding"){
        for(double y:{5.,9.6,14.2,18.8})line(5,y,19,y,a,y==9.6?2.8:1.4);
        line(5,20,19,4,base,4);line(5,20,19,4,white);
    }else return drawGeometry(id);
    return true;
}

// Geometry
bool Artwork::drawGeometry(const QString& id){
    if(id=="crop"){
        path({{7,4},{7,17},{20,17}},a,2.1);path({{4,7},{17,7},{17,20}},white,2.1);
        line(10,14,14,10,dim,1.5);
    }else if(id=="center"){
        brackets();ring(12,12,4.9,white);dot(12,12,1.5,a);
    }else if(id=="panel-perspective"){
        path({{4,4},{19,7},{19,17},{4,20},{4,4}},a);
        for(auto q:{QPointF(4,4),QPointF(19,7),QPointF(19,17),QPointF(4,20)})dot(q.x(),q.y(),1.6,white);
    }else if(id=="panel-canvas"){
        brackets(12,12,8);box(8,8,8,8,white,.8);
    }else if(id=="panel-clone"){
        path({{5,16},{6,12},{10,12},{9,7}},a);
        arc(12,7,3,0,180,a);path({{15,7},{14,12},{18,12},{19,16},{5,16}},a);
        line(6,19,18,19,white,2);
    }else if(id=="resize"||id=="menu-resize"||id=="pipp-resize"){
        box(4,12,8,8,white);arrow(10,14,19.5,4.5,a,5);path({{13.5,4.5},{19.5,4.5},{19.5,10.5}},a);
    }else if(id=="panel-dimensions"||id=="panel-resample"){
        box(5,5,14,14,a);arrow(9,15,15,9,white);
    }else if(id=="menu-orient"){
        fill({{4,18},{9.5,6},{9.5,18}},white);fill({{20,18},{14.5,6},{14.5,18}},a);
        line(12,4,12,20,a,1.25);
    }else if(id=="menu-bin"||id=="pipp-bin"){
        matrix(2);box(9,9,6,6,base,1,1.9);dot(12,12,2.8,white);
    }else if(id=="menu-translate"){
        for(auto end:{QPointF(12,4),QPointF(12,20),QPointF(4,12),QPointF(20,12)})
            arrow(12,12,end.x(),end.y(),end.x()==12?white:a);
    }else if(id=="menu-rotate"){
        turn();box(9,9,6,6,white,.8);
    }else if(id=="pipp-orient"){
        turn();fill({{10,8},{16,12},{10,16}},white);
    }else if(id=="pipp-aoi"){
        brackets(11,13,6.7);dot(11,13,2.6,white);arrow(14,10,20,4,a,3.5);
    }else if(id=="solar-north"){
        ring(12,12,7,a);fill({{12,2.5},{16.1,15},{12,12},{7.9,15}},white);dot(12,16.2,1.5,gold);
    }else return drawStacking(id);
    return true;
}

// Analysis and stacking
bool Artwork::drawStacking(const QString& id){
    if(id=="analyze"||id=="best"||id=="ranked-export"||id=="as4-quality"){
        chart();path({{5,6},{9,7},{12,10},{16,11},{20,16}},a,2);
        for(double x:{6.,9.,12.})line(x,17,x,x+4,white,1.5);
    }else if(id=="stabilize"||id=="as4-reference"){
        brackets();ring(12,12,3.3,white);line(4,12,8,12,a);line(16,12,20,12,a);
    }else if(id=="stack"){
        stack(8);for(double x:{8.,12.,16.})dot(x,8,1.1,base);
    }else if(id=="drizzle"||id=="as4-drizzle"){
        for(int i=0;i<3;i++)for(int j=0;j<3;j++){
            dot(5.4+i*5.3,5.4+j*5.3,1.48,a);dot(8+i*5.3,8+j*5.3,1.23,white);
        }
    }else if(id=="cfa-drizzle"){
        matrix(4,true);line(4,20,20,4,base,3.6);arrow(6,18,19,5,white);
    }else if(id=="sigma-stack"||id=="as4-sigma"){
        path({{18,5},{6,5},{12,11},{6,17},{18,17}},white,2.2);line(6,20,18,20,a);
    }else if(id=="multi-stack"||id=="as4-options"){
        stack(8,2);line(5,18,8,18,white,2.4);line(11,18,19,18,a,2.4);
    }else if(id=="fourier"){
        wave(8,3,a);wave(16,3,white);
    }else if(id=="speckle"){
        for(auto q:{QPointF(5,8),QPointF(11,5),QPointF(18,6),QPointF(6,17),QPointF(17,18),QPointF(11,19),QPointF(19,12)})
            dot(q.x(),q.y(),1.35,a);
        plus(11.5,11.7,3.4,white);dot(11.5,11.7,2,white);
    }else if(id=="as3"||id=="as3-stack"){
        box(5,4,13,16,a);line(8,8,15,8,white);line(8,12,11,12,white);
        dot(16,16,5,base);
        if(id=="as3")arrow(12,16,20,16,white,3.8);
        else arrow(20,16,12,16,white,3.8);
    }else if(id=="as4-original"){
        stack(9);plus(17,6,3,base);plus(17,6,2.5,white);
    }else if(id=="limb-stabilize"){
        brackets();arc(14.5,14.5,8,75,120,white,2.2);dot(14,14,2.1,gold);
    }else if(id=="imppg-limb"){
        arc(15,16,9,70,121,gold,2.2);arrow(9,9,4,4,white);dot(14,15,3,a);
    }else if(id=="imppg-phase"){
        wave(11,4,a);line(12,4,12,20,white);pin(12,11,white);
    }else if(id=="register"){
        box(4.5,4.5,11,11,a);box(8.5,8.5,11,11,white);plus(12,12,1.55,a);
    }else if(id=="pipp-anchor"){
        ring(12,7,2.6,a);line(12,10,12,19,a);line(7,12,17,12,white);
        arc(12,12,7,200,140,a,2);
    }else if(id=="pipp-center"){
        brackets();planet(12,12,4.7);
    }else return drawDetail(id);
    return true;
}

// Frequency, detail and denoising
bool Artwork::drawDetail(const QString& id){
    if(id=="panel-spectrum"||id=="panel-notch"){
        for(double x:{5.,12.,19.})for(double y:{5.,12.,19.})dot(x,y,x==12&&y==12?2.8:1.05,a);
        if(id=="panel-spectrum"){plus(12,12,5,white);dot(12,12,1.8,white);}
        else {ring(12,12,5,white);line(8,16,16,8,white);}
    }else if(id=="panel-kernel"){
        matrix(5);
    }else if(id=="panel-psf"||id=="panel-psf-apply"){
        ring(12,12,7.9,dim,1.25);ring(12,12,5.1,a);dot(12,12,2.2,white);
        if(id=="panel-psf-apply")check(16.5,16.5);
    }else if(id=="menu-gaussian"||id=="as4-prefilter"){
        curve({4,17},{10,17},{8,6},{12,6},a,2.15);
        curve({12,6},{16,6},{14,17},{20,17},white,2.15);
    }else if(id=="menu-median"){
        for(double x:{5.,8.5,12.,15.5,19.})line(x,18,x,15-(x-5)*.8,x==12?white:a,x==12?2.7:1.8);
    }else if(id=="menu-impulse"){
        path({{4,15},{9,15},{12,5},{15,15},{20,15}},dim,2);line(5,11,19,11,white);
    }else if(id=="menu-vancittert"){
        path({{4,18},{9,6},{14,18},{19,6}},a,2);arrow(12,12,20,12,white);
    }else if(id=="wavelet"){
        wave(12,5.4,white);dot(4,12,1.6,a);dot(20,12,1.6,a);
    }else if(id=="wiener"){
        path({{4,6},{8,18},{12,9},{16,18},{20,6}},a,2);
        dot(12,9,1.9,white);
    }else if(id=="rl"||id=="imppg-rl"){
        turn();dot(12,12,4,dim);dot(12,12,2,white);
    }else if(id=="unsharp"||id=="imppg-usm"||id=="imppg-fixed-usm"){
        path({{4,16},{9,16},{10,19},{13,5},{14,8},{20,8}},white,2);
        line(5,12,19,12,a,1.35);
    }else if(id=="wavelet-layers"||id=="registax-wavelets"||id=="rwv-wavelets"){
        for(double y:{6.3,12.,17.7})wave(y,1.95,y==12?white:a);
    }else if(id=="registax-original"){
        wave(9,3.6,a);path({{5,18},{9,14},{13,18},{17,14}},white);
    }else if(id=="registax-filter"){
        for(double x:{6.,12.,18.})for(double y:{6.,12.,18.})dot(x,y,1.45,a);
        wave(12,3.1,white);
    }else if(id=="local-enhance"||id=="astro-original"){
        brackets();path({{6,15},{12,8},{18,15}},white,2);dot(12,15,1.55,a);
    }else if(id=="astro-noise"){
        for(int i=0;i<3;++i)for(int j=0;j<=i;++j)dot(6+5.8*i,12+(j-i*.5)*5.2,2.7-.43*i,std::array{red,green,blue}[i]);
    }else if(id=="astro-motion"){
        line(4,8,9,8,a);line(6,12,12,12,a);line(4,16,9,16,a);ring(15,12,4.6,white);
    }else if(id=="chroma"){
        rgb(11,11,3.95);check(16,16);
    }else return drawTone(id);
    return true;
}

// Tone, colour and measurement
bool Artwork::drawTone(const QString& id){
    if(id=="intensity-profile"){
        chart();path({{5,16},{8,11},{10,14},{13,5},{16,12},{20,9}},white);
        pin(5,16,a);pin(20,9,a);
    }else if(id=="panel-arithmetic"){
        plus(7.5,8,3,white);line(14,8,20,8,a);line(5,14,10,19,a);
        line(10,14,5,19,a);line(14,15,20,15,white);line(14,18.5,20,18.5,white);
    }else if(id=="menu-invert"){
        split();
    }else if(id=="menu-threshold"){
        path({{4,17},{12,17},{12,7},{20,7}},white,2.2);line(4,12,20,12,a,1.4);
    }else if(id=="difference"){
        ring(9,12,5.6,white);ring(15,12,5.6,a);line(12,7.6,12,16.4,a,2.5);
    }else if(id=="astro-equalize"||id=="imppg-normal"){
        for(double x:{5.,8.5,12.,15.5,19.})line(x,9,x,18,a,2);
        line(4,5.5,20,5.5,white);
    }else if(id=="astro-local"){
        split();brackets(12,12,8);
    }else if(id=="astro-hdr"){
        for(int i=0;i<3;i++)dot(8+i*4,12,5,std::array{dim,a,white}[i]);
    }else if(id=="imppg-exposure"||id=="menu-gamma"){
        line(5,19,19,5,white,2);plus(7,7,2.5,a);line(14,17,19,17,a);
    }else if(id=="imppg-points"||id=="imppg-curve"){
        chart();curve({5,18},{15,18},{9,6},{20,5},a,2.1);
        pin(9,17,white);pin(15,7,white);
    }else if(id=="pipp-exposure"){
        film();line(8,14,16,10,white,1.8);dot(12,12,1.9,white);
    }else if(id=="pipp-histogram"){
        box(4,5,16,14,a);for(int i=0;i<4;i++)line(7+i*3.3,16,7+i*3.3,std::array{13.,8.,10.,14.}[i],white);
    }else if(id=="background-plane"){
        fill({{4,15},{15,5},{20,9},{9,19}},dim);
        for(auto q:{QPointF(4,15),QPointF(15,5),QPointF(20,9),QPointF(9,19)})pin(q.x(),q.y(),white);
        line(9,14,15,10,a);
    }else if(id=="stretch"||id=="autostf"||id=="panel-levels"){
        histogram(true);
    }else if(id=="solar-photometry"){
        sun(10,10,3.9);
        for(auto q:{QPointF(8,16),QPointF(13,14),QPointF(17,16)})dot(q.x(),q.y(),3.6,white);
        line(7,18,18,18,white,3);
    }else if(id=="solar-colorize"){
        dot(12,12,8,red);dot(13,11,6.2,gold);dot(14,10,3.6,white);
    }else if(id=="panel-swap"){
        arrow(5,7.5,19,7.5,red,3.9);arrow(19,16.5,5,16.5,blue,3.9);line(9,12,15,12,green);
    }else if(id=="menu-rgb-gain"){
        for(int i=0;i<3;++i)line(6+6*i,18,6+6*i,std::array{11.,5.,8.}[i],std::array{red,green,blue}[i],3.5);
    }else if(id=="menu-saturation"){
        fill({{12,3},{18,13},{6,13}},a);dot(12,14,6,a);arc(12,14,3.4,180,90,white);
    }else if(id=="rgbalign"){
        for(int i=0;i<3;i++)ring(12,12,7.5-2.75*i,std::array{red,green,blue}[i],1.8);
    }else if(id=="rgb-shift"){
        for(int i=0;i<3;i++)arrow(4+i*1.8,6+i*6,16+i*1.8,6+i*6,std::array{red,green,blue}[i]);
    }else if(id=="color-calibrate"){
        path({{6,16},{15,7},{17,9},{8,18},{5,19},{6,16}},white);
        line(12,7,17,12,a,2);dot(17.5,6.5,2.6,a);dot(16,17.5,2.2,green);
    }else if(id=="rgb-combine"){
        rgb(12,12,4.35);
    }else if(id=="lrgb"){
        rgb();dot(12,12,3.6,base);dot(12,12,2.65,white);
    }else if(id=="astro-hsl"){
        arc(12,12,7,5,110,red,3.4);arc(12,12,7,125,110,green,3.4);arc(12,12,7,245,110,blue,3.4);
        dot(12,12,2.7,white);
    }else if(id=="imppg-awb"){
        for(int i=0;i<3;i++)line(5+2*i,5+7*i,13,12,std::array{red,green,blue}[i],2);
        plus(16,12,3.5,white);dot(16,12,2.3,white);
    }else if(id=="imppg-align-rgb"){
        for(int i=0;i<3;i++)wave(8+4*i,2.9,std::array{red,green,blue}[i]);
    }else if(id=="imppg-channel-settings"){
        brightness();dot(6,13,2,red);dot(12,8,2,green);dot(18,15,2,blue);
    }else if(id=="pipp-mono"){
        film();dot(12,12,3.1,white);
    }else if(id=="extract-channel"||id=="imppg-channel"){
        for(int i=0;i<3;i++)line(9,12,18,5+i*7,std::array{red,green,blue}[i],2.15);
        line(4,12,9,12,white,2.4);
    }else if(id=="panel-polarization"){
        for(int i=0;i<6;i++){
            const double u=std::cos(i*1.0471975512),v=std::sin(i*1.0471975512);
            line(12+u*3.5,12+v*3.5,12+u*8,12+v*8,i%2?a:white,2);
        }
        dot(12,12,1.7,white);
    }else return drawPlanet(id);
    return true;
}

// Planetary geometry, rotation, maps and planning
bool Artwork::drawPlanet(const QString& id){
    if(id=="drift-pair"){
        planet(8,9,4.6);planet(16,15,4.6);arrow(14,5,19,9,white);
    }else if(id=="drift-average"){
        for(double y:{6.,12.,18.})line(5,y,19,y,y==12?white:a,y==12?2.6:1.45);
        dot(8,6,2.1,a);dot(16,18,2.1,a);
    }else if(id=="drift-chart"){
        line(12,4,12,20,dim);line(4,12,20,12,dim);
        path({{10,4},{6,8},{15,11},{18,15},{10,20}},white,2);
    }else if(id=="drift-track"){
        chart();path({{6,16},{11,10},{15,12},{19,5}},a);
        for(auto q:{QPointF(6,16),QPointF(11,10),QPointF(15,12),QPointF(19,5)})pin(q.x(),q.y(),white);
    }else if(id=="latitude-convert"){
        ring(12,12,7.7,a);line(4,12,20,12,dim);line(12,12,17,6,white);
        line(7,8,18,8,a);arc(12,12,4,0,50,white);
    }else if(id=="surface-distance"){
        ring(12,12,7.9,dim);curve({6,14},{8,6},{13,6},{18,9},a);
        pin(6,14,white);pin(18,9,white);
    }else if(id=="longitude-rate"){
        arc(12,14,7.5,-17,214,a,2);line(12,14,17,8,white);dot(12,14,2.2,white);
        line(7,18,17,18,a);
    }else if(id=="saturn-rings"){
        p.translate(12,12);p.rotate(-24);dot(0,0,5.4,a);
        for(const auto c:{base,white}){
            stroke(c,c==base?3.4:1.4);p.drawArc(QRectF(-9,-3.3,18,6.6),53*16,-286*16);
        }
    }else if(id=="satellite-offset"){
        planet(9,14,5);dot(18,6,2.2,white);path({{9,7},{9,5},{14,5}},a);line(18,10,18,14,a);
    }else if(id=="derotate"||id=="wj-image-derotation"||id=="as4-field"){
        turn();planet(12,12,4.6);
    }else if(id=="derotate-rgb"||id=="wj-rgb-derotation"){
        turn();rgb(12,12,2.6);
    }else if(id=="derotate-stack"||id=="wj-video-derotation"){
        film();arc(12,12,4.4,0,259,white);path({{10,14},{12,16.6},{9,17}},white);
    }else if(id=="derotate-windows"){
        for(double x:{6.,12.,18.})box(x-2.1,6,4.2,8,x==12?white:a,.8);
        arrow(6,18,18,18,white);
    }else if(id=="derotation-calibrate"){
        brackets(12,12,8);globe(12,12,5.4);
    }else if(id=="derotate-combine"){
        stack(10,2);dot(12,9,6,base);planet(12,9,4.9);
    }else if(id=="disk-calibration"||id=="diskgrid"||id=="wj-original"||id=="wj-measure"){
        globe();
    }else if(id=="diskmap"){
        map();
    }else if(id=="disk-atlas"){
        path({{4,7},{9,5},{15,7},{20,5},{20,17},{15,19},{9,17},{4,19},{4,7}},a);
        line(9,5,9,17,white);line(15,7,15,19,white);
    }else if(id=="observation-planner"){
        box(4,6,16,13,a);line(4,10,20,10,dim);
        for(double x:{8.,16.})line(x,4,x,7,white,2.3);
        check(12,14);
    }else if(id=="surface-atlas"){
        ring(12,12,7.9,a);dot(10,9,2.6,dim);ring(14.8,14.6,2.2,white,1.25);dot(8.4,15,1.3,a);
    }else if(id=="satellite-view"){
        planet(12,12,5);stroke(dim,1.35);p.drawEllipse(QPointF(12,12),8.5,7);
        dot(6,7,1.8,white);dot(20,14,1.6,white);dot(9,18.5,1.35,white);
    }else if(id=="wj-measurement-time"){
        ring(12,12,7.6,a);path({{12,7},{12,12},{16,14}},white,2);
    }else if(id=="wj-ephemeris"){
        line(4,18,20,18,white);arc(12,16,7.4,0,180,a);plus(15,8.5,3,white);dot(15,8.5,1.9,white);
    }else if(id=="wj-table"){
        box(4,5,16,14,a);line(4,10,20,10,white);line(10,10,10,19,a);line(4,14.5,20,14.5,a);
    }else return false;
    return true;
}
} // namespace

bool paintToolArtwork(QPainter& painter,const QString& id,QColor accent,bool night){
    return Artwork(painter,accent,night).paint(id);
}

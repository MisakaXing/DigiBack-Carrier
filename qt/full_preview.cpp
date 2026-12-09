#include "enhanced_preview_envelope.h"
#include "jpeg_capture_exif.h"
#include "white_balance.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <libraw/libraw.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <stdexcept>

namespace {
void require(bool cond,const QString &msg){if(!cond)throw std::runtime_error(msg.toStdString());}
void check(int result){require(result==LIBRAW_SUCCESS,QString::fromLatin1(libraw_strerror(result)));}
QJsonObject object(const QByteArray &bytes){
    QJsonParseError e;auto d=QJsonDocument::fromJson(bytes,&e);
    require(e.error==QJsonParseError::NoError&&d.isObject(),"Expected a JSON object");return d.object();
}
using Gains=std::array<float,3>;
bool valid(const Gains &g){return std::all_of(g.begin(),g.end(),[](float x){return std::isfinite(x)&&x>0&&x<=65535;});}
void apply(LibRaw &raw,Gains g){
    require(valid(g),"Invalid white balance gains");
    for(int i=0;i<3;++i){const auto v=g[i]/g[1];require(v>=0.025f&&v<=40.f,"Unsupported white balance ratio");raw.imgdata.params.user_mul[i]=v;}
    raw.imgdata.params.user_mul[3]=1;raw.imgdata.params.use_camera_wb=0;raw.imgdata.params.use_auto_wb=0;
}
QString setupWb(LibRaw &raw,const QJsonObject &meta,const QJsonObject &options,QJsonArray &warnings){
    auto &d=raw.imgdata;QString mode=options["wb_mode"].toString("shot");
    if(mode=="locked"){auto a=options["wb_gains"].toArray();require(a.size()==3,"Locked WB needs 3 gains");
      apply(raw,{float(a[0].toDouble()),float(a[1].toDouble()),float(a[2].toDouble())});return mode;}
    if(mode!="shot"&&mode!="auto"){
        const auto profile=resolveCameraWhiteBalanceModel(meta["model_id"].isDouble()?std::optional<uint32_t>(uint32_t(meta["model_id"].toInt())):std::nullopt,
                meta["model"].toString(),QString::fromLatin1(d.idata.make),QString::fromLatin1(d.idata.model));
        if(profile.resolved&&profile.color){
            if(mode=="custom-temperature"){
                apply(raw,cameraTemperatureTint(profile.key,options["wb_temperature"].toInt(5500),options["wb_tint"].toInt()));return mode;}
            if(cameraWhiteBalancePresets(profile.key).contains(mode)){apply(raw,cameraWhiteBalancePreset(profile.key,mode));return mode;}
            if(mode=="cloudy"||mode=="shade"||mode=="hmi"){apply(raw,cameraDerivedWhiteBalancePreset(profile.key,mode));return mode;}
        }
        warnings.append("该后背缺少此白平衡预设的校准表，已回退到拍摄白平衡");mode="shot";
    }
    const Gains camera{d.color.cam_mul[0],d.color.cam_mul[1],d.color.cam_mul[2]};
    if(mode=="shot"&&valid(camera)){d.params.use_camera_wb=1;d.params.use_auto_wb=0;return mode;}
    if(mode=="shot")warnings.append("照片没有有效的拍摄白平衡，改用 LibRaw 自动白平衡");
    d.params.use_camera_wb=0;d.params.use_auto_wb=1;return "auto";
}
quint64 budget(){
    constexpr quint64 MiB=1024*1024;
    quint64 limit=1536*MiB;
#ifdef Q_OS_LINUX
    // Leave memory for the GUI, kernel, display buffers and filesystem. Fail
    // gracefully before unpack, rather than relying on the kernel OOM killer.
    QFile f("/proc/meminfo");if(f.open(QIODevice::ReadOnly)){
       for(const auto &line:f.readAll().split('\n'))if(line.startsWith("MemAvailable:")){
           const auto cols=line.simplified().split(' ');bool ok=false;
           const auto k=cols.size()>1?cols[1].toULongLong(&ok):0;
           if(ok){const auto available=k*1024;limit=std::min<quint64>(limit,available>240*MiB?available-240*MiB:0);}break;}
    }
    auto text=[](const QString &file){QFile f(file);return f.open(QIODevice::ReadOnly)?f.read(100).trimmed():QByteArray();};
    bool maxGood=false,curGood=false;const auto max=text("/sys/fs/cgroup/memory.max").toULongLong(&maxGood);
    const auto cur=text("/sys/fs/cgroup/memory.current").toULongLong(&curGood);
    if(maxGood&&curGood){auto remaining=max>cur?max-cur:0;limit=std::min<quint64>(limit,remaining>160*MiB?remaining-160*MiB:0);}
#endif
    return limit;
}
int run(const QStringList &a){
    const bool live=a.size()>1&&a[1]=="--capture";
    if((!live&&a.size()!=2)||(live&&a.size()!=5&&a.size()!=6))return 2;
    QString source=a[live?2:1],dst,metaPath,derived;
    QJsonObject meta,options;QJsonArray warnings;
    if(live){
        dst=QFileInfo(a[3]).absoluteFilePath();metaPath=QFileInfo(a[4]).absoluteFilePath();
        const auto in=QFileInfo(source);const auto dir=in.dir().canonicalPath();
        require(!dir.isEmpty()&&in.isFile()&&!in.isSymLink()&&in.size()>20&&in.size()<=600LL*1024*1024,"Missing or oversized Enhanced IIQ");
        require(QFileInfo(dst).dir().canonicalPath()==dir&&QFileInfo(metaPath).dir().canonicalPath()==dir&&!QFileInfo(metaPath).isSymLink()&&
                 (QFileInfo(dst).suffix().compare("jpg",Qt::CaseInsensitive)==0||QFileInfo(dst).suffix().compare("jpeg",Qt::CaseInsensitive)==0),"Enhanced output and metadata must be siblings of the original IIQ");
        require(QFileInfo(dst).absoluteFilePath()!=in.absoluteFilePath()&&QFileInfo(dst).absoluteFilePath()!=metaPath,"Refusing to overwrite input");
        derived=QDir(dir).filePath("capture-preview.IIQ");require(in.absoluteFilePath()!=derived,"Input is not the original Enhanced capture");
        QFile f(metaPath);require(f.open(QIODevice::ReadOnly)&&f.size()>0&&f.size()<=256*1024,"Invalid Enhanced metadata");
        meta=object(f.readAll());require(meta["capture_protocol"]=="enhanced","Expected Enhanced metadata");
        const double ms=meta["captured_at_unix_ms"].toDouble();
        require(ms>0&&JpegCaptureExif::Detail::captureUtc(ms).isValid(),"Missing or invalid Enhanced receipt timestamp");
        if(a.size()==6)options=object(a[5].toUtf8());
    }
    LibRaw raw;auto &d=raw.imgdata;const auto mem=live?budget():0;
#if LIBRAW_VERSION >= LIBRAW_MAKE_VERSION(0,21,0)
    if(live)d.rawparams.max_raw_memory_mb=unsigned(std::max<quint64>(1,mem/(1024*1024)));
#elif LIBRAW_VERSION >= LIBRAW_MAKE_VERSION(0,20,0)
    if(live)d.params.max_raw_memory_mb=unsigned(std::max<quint64>(1,mem/(1024*1024)));
#endif
    d.params.use_camera_wb=1;d.params.output_color=1;d.params.output_bps=8;d.params.user_qual=0;
    check(raw.open_file(QFile::encodeName(source).constData()));
    const auto size=d.sizes;
    const quint64 n=quint64(size.raw_width)*size.raw_height;
    require(n>0&&n<=180000000,"RAW dimensions out of range");
    QString wb;
    if(live){
        require(!meta.contains("sensor_width")||meta["sensor_width"].toInt()==size.raw_width,"IIQ width disagrees with received frame");
        require(!meta.contains("sensor_height")||meta["sensor_height"].toInt()==size.raw_height,"IIQ height disagrees with received frame");
        require(n*18+64*1024*1024<=mem,"内存不足，已保留原始 IIQ，未转码");
        wb=setupWb(raw,meta,options,warnings);
        if(d.idata.make[0])meta["file_make"]=QString::fromLatin1(d.idata.make);
        if(d.idata.model[0])meta["file_model"]=QString::fromLatin1(d.idata.model);
        if(d.other.iso_speed>0&&d.other.iso_speed<65535)meta["iso"]=int(std::lround(d.other.iso_speed));
        if(d.other.aperture>0)meta["f_number"]=double(d.other.aperture);
        if(d.other.focal_len>0)meta["focal_length_mm"]=double(d.other.focal_len);
    }
    check(raw.unpack());check(raw.dcraw_process());
    int err=LIBRAW_SUCCESS;
    std::unique_ptr<libraw_processed_image_t,decltype(&LibRaw::dcraw_clear_mem)> pixels(raw.dcraw_make_mem_image(&err),LibRaw::dcraw_clear_mem);
    check(err);require(pixels&&pixels->type==LIBRAW_IMAGE_BITMAP&&pixels->colors==3&&pixels->bits==8&&pixels->width&&pixels->height&&
        quint64(pixels->width)*pixels->height*3<=pixels->data_size,"LibRaw did not return a full RGB image");
    const Gains wbGains{d.color.pre_mul[0],d.color.pre_mul[1],d.color.pre_mul[2]};
    raw.recycle();
    const QImage image(pixels->data,pixels->width,pixels->height,pixels->width*3,QImage::Format_RGB888);
    if(!live){QFile output;require(output.open(stdout,QIODevice::WriteOnly)&&image.save(&output,"JPEG",92)&&output.flush(),"Could not write full-size preview");return 0;}
    QString error;
    require(EnhancedPreview::withThumbnail(source,derived,image,meta,error),error);
    require(JpegCaptureExif::save(image,dst,meta,error),error);
    QJsonObject report{{"event","render_complete"},{"pipeline","libraw-enhanced"},{"output",dst},{"dimensions",QJsonArray{image.width(),image.height()}},
        {"iiq",QJsonObject{{"status","saved"},{"output",derived},{"original",QFileInfo(source).absoluteFilePath()},{"jpeg_capture_time",QJsonObject{{"status","synchronized"}}}}},
        {"wb_mode",wb},{"warnings",warnings}};
    if(valid(wbGains))report["wb"]=QJsonArray{wbGains[0]/wbGains[1],1.,wbGains[2]/wbGains[1]};
    const auto json=QJsonDocument(report).toJson(QJsonDocument::Compact);
    std::fwrite(json.constData(),1,json.size(),stdout);std::fputc('\n',stdout);return 0;
}
}
int main(int argc,char **argv){
    QCoreApplication app(argc,argv);
    try{return run(app.arguments());}
    catch(const std::exception &e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}

#include "../qt/wb_service.h"
#include <QCoreApplication>
#include <QTemporaryDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <cmath>
#include <iostream>
#include <stdexcept>
static void check(bool ok,const char *message){if(!ok)throw std::runtime_error(message);}
static bool rejects(const QJsonObject &q){try{processWhiteBalanceRequest(q);return false;}catch(const std::exception &){return true;}}
int main(int argc,char **argv){QCoreApplication app(argc,argv);try{
 auto catalog=processWhiteBalanceRequest({{"operation","catalog"}});check(catalog["catalog"].toObject()["registered_models"].toInt()==60,"Catalog coverage lost");
 auto preset=processWhiteBalanceRequest({{"operation","preset"},{"model_id",80},{"preset","daylight"}});
 auto g=preset["camera_rgb_gains"].toArray();check(std::abs(g[0].toDouble()-2.85)<1e-6&&std::abs(g[2].toDouble()-1.47)<1e-6,"H25 native gains not retained");
 check(!preset["whole_image_capture_one_equivalence"].toBool(),"Module overclaims image equivalence");
 check(rejects({{"operation","preset"},{"model_id",80},{"model","P25"},{"preset","daylight"}}),"Conflicting model accepted");
 check(rejects({{"operation","preset"},{"model_id",83},{"preset","daylight"}}),"P30 variant guessed");
 auto ordinary=processWhiteBalanceRequest({{"operation","preset"},{"model_id",83},{"file_make","Phase One"},{"file_model","P30"},{"preset","daylight"}});
 auto batch=processWhiteBalanceRequest({{"operation","preset"},{"model_id",83},{"file_make","Phase One"},{"file_model","P 30 CM00"},{"preset","daylight"}});
 check(ordinary["camera_rgb_gains"]!=batch["camera_rgb_gains"],"P30 variants conflated");
 const auto calibrated=processWhiteBalanceRequest({{"operation","preset"},{"model_id",80},{"preset","daylight"},{"per_body_red_blue_scales",QJsonArray{1.1,0.8}}});
 check(std::abs(calibrated["camera_rgb_gains"].toArray()[0].toDouble()-2.85*1.1)<1e-6,"Per-body red calibration not applied");
 check(std::abs(calibrated["camera_rgb_gains"].toArray()[2].toDouble()-1.47*0.8)<1e-6,"Per-body blue calibration not applied");
 check(rejects({{"schema_version",2},{"operation","catalog"}}),"Unknown protocol schema accepted");
 QTemporaryDir temp;check(temp.isValid(),"Cannot create test directory");QFile file(temp.filePath("proxy.bin"));check(file.open(QIODevice::WriteOnly),"Cannot create fixture");file.write(QByteArray(120*100*6,'\0'));file.close();
 QJsonObject automatic{{"operation","auto"},{"model_id",80},{"input_domain","linear-camera-rgb16-before-wb"},{"width",120},{"height",100},{"rgb16le_file",file.fileName()}};
 const auto out=processWhiteBalanceRequest(automatic);check(out["confidence"].toDouble()==0,"Black image confidence must remain zero");
 check(out["camera_rgb_gains"].toArray().size()==3&&out["proxy_sha256"].toString().size()==64,"Auto result contract missing");
 auto wrong=automatic;wrong["input_domain"]="srgb";check(rejects(wrong),"Display RGB incorrectly accepted");
 wrong=automatic;wrong["width"]=121;check(rejects(wrong),"Wrong file length accepted");
 wrong=automatic;wrong["width"]=8192;wrong["height"]=8192;check(rejects(wrong),"Excessive proxy accepted");
 wrong=automatic;wrong["width"]=120.5;check(rejects(wrong),"Fractional dimension accepted");
 wrong=automatic;wrong["reference_gains"]=QJsonArray{0,1,1};check(rejects(wrong),"Zero reference accepted");
 std::cout<<"WB module protocol, original H25/P30 presets, zero-signal and malformed-input checks passed\n";return 0;
 }catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}

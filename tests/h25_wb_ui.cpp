#define main phaseoneApplicationMain
#include "../qt/main.cpp"
#undef main
#include <QTemporaryDir>
int main(int argc,char **argv){QApplication app(argc,argv);try{
 QTemporaryDir temp;qputenv("PHASEONE_SETTINGS_FILE",(temp.path()+"/settings.ini").toUtf8());
 auto legacy=viewerSettings();
 legacy->setValue("render/options",QStringLiteral(R"({"color_pipeline":"generic","c1_profile":"Product Flash","wb_mode":"daylight"})"));legacy->sync();
 Viewer viewer;viewer.setAutomatic(false);
 auto *devices=viewer.findChild<QComboBox*>("devices");
 auto *pipeline=viewer.findChild<QComboBox*>("colorPipeline");auto *profile=viewer.findChild<QComboBox*>("cameraProfile");
 auto *modes=viewer.findChild<QComboBox*>("wbMode");auto *methods=viewer.findChild<QComboBox*>("wbAutoMethod");
 if(pipeline->currentData()!="c1-lightphase-v9"||profile->currentData()!="Outdoor Daylight"||modes->currentData()!="daylight")
     throw std::runtime_error("LightPhase generic settings did not migrate to original ICC while preserving WB");
 auto *pipelines=qobject_cast<QStandardItemModel*>(pipeline->model());
 if(pipelines->item(pipeline->findData("generic"))->isEnabled())throw std::runtime_error("LightPhase generic option enabled");
 devices->addItem("H25",QJsonObject{{"model","H 25"},{"model_id",80},{"supported",true},{"iso_values",QJsonArray{50,100,200,400}}});
 if(pipeline->currentData()!="c1-lightphase-v9"||profile->currentData()!="Outdoor Daylight")throw std::runtime_error("H25 C1 defaults missing");
 if(pipelines->item(pipeline->findData("generic"))->isEnabled())throw std::runtime_error("H25 generic option enabled");
 for(const QString &mode:QStringList{"c1-lightphase","c1-lightphase-v9"}){pipeline->setCurrentIndex(pipeline->findData(mode));if(pipeline->currentData()!=mode)throw std::runtime_error("H25 Capture One pipeline forced back");}
 pipeline->setCurrentIndex(pipeline->findData("c1-lightphase-v9"));if(!profile->isEnabled())throw std::runtime_error("H25 profiles disabled");
 auto *items=qobject_cast<QStandardItemModel*>(modes->model());
 for(int i=0;i<modes->count();++i){if(!items->item(i)->isEnabled())throw std::runtime_error("H25 WB mode disabled");modes->setCurrentIndex(i);if(modes->currentIndex()!=i)throw std::runtime_error("H25 WB mode forced back");}
 modes->setCurrentIndex(modes->findData("auto"));methods->setCurrentIndex(methods->findData("camera-auto"));
 if(methods->currentData()!="camera-auto"||!methods->isEnabled())throw std::runtime_error("H25 camera-auto disabled");
 QJsonObject meta{{"crop",QJsonArray{26,22,4096,5455}},{"display_rotation_clockwise_degrees",90}};
 auto box=neutralBoxForPreviewPoint(meta,QPoint(0,0),QSize(5455,4096),0);
 if(box[0].toInt()!=26||box[1].toInt()!=5445)throw std::runtime_error("H25 rotated neutral coordinate wrong");
 devices->addItem("P25",QJsonObject{{"model","P25"},{"model_id",82},{"recognized",true}});
 devices->setCurrentIndex(1);
 if(pipeline->currentData()!="c1-p25-v9"||profile->currentData()!="Product Flash"||modes->currentData()!="shot")
     throw std::runtime_error("P25 Capture One defaults or model isolation missing");
 devices->addItem("P20",QJsonObject{{"model","P20"},{"model_id",81},{"recognized",true}});
 devices->setCurrentIndex(2);
 if(pipeline->currentData()!="generic"||profile->isEnabled())throw std::runtime_error("Unimplemented model selected another back's profile");
 std::cout<<"LightPhase/H25 original ICC defaults, model isolation and H25 white-balance UI passed"<<std::endl;return 0;
 }catch(const std::exception &e){std::cerr<<e.what()<<std::endl;return 1;}}

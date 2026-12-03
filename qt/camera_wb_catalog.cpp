#include "camera_wb_catalog.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>
#include <algorithm>
#include <cmath>
#include <stdexcept>
namespace {
#include "camera_wb_catalog_data.inc"
struct IdProfile {uint32_t id;QString name,selection;QStringList tables;};
struct FileRoute {QString factory,imageClass;QStringList makes,models;QString table;};
struct Catalog {
 QString source;std::vector<CameraWBTable> tables;std::vector<IdProfile> models;std::vector<FileRoute> routes;
 Catalog(){
  const auto doc=QJsonDocument::fromJson(QByteArray(cameraWBCatalogJson));
  if(!doc.isObject())throw std::runtime_error("Invalid embedded native WB catalog");const auto root=doc.object();source=root["source_sha256"].toString();
  auto strings=[](const QJsonArray &a){QStringList r;for(auto v:a)r<<v.toString();return r;};
  for(auto v:root["tables"].toArray()){
   const auto o=v.toObject();CameraWBTable t;t.key=o["key"].toString();t.namedFunctionVa=o["named_va"].toString();t.kelvinFunctionVa=o["kelvin_va"].toString();t.color=o["color"].toBool();
   const auto names=o["named"].toObject();for(auto i=names.begin();i!=names.end();++i){const auto rgb=i.value().toArray();if(rgb.size()!=3)throw std::runtime_error("Malformed native WB preset");t.named.push_back({i.key(),{rgb[0].toDouble(),rgb[1].toDouble(),rgb[2].toDouble()}});}
   for(auto p:o["kelvin"].toArray()){const auto q=p.toObject();const auto rgb=q["rgb"].toArray();if(rgb.size()!=3)throw std::runtime_error("Malformed native WB point");t.temperatures.push_back({q["k"].toDouble(),rgb[0].toDouble(),rgb[1].toDouble(),rgb[2].toDouble()});}
   if(t.key.isEmpty()||t.temperatures.size()<3||t.color!=!t.named.empty())throw std::runtime_error("Invalid native WB table identity");
   for(size_t i=0;i<t.temperatures.size();++i){const auto &p=t.temperatures[i];if(!std::isfinite(p.kelvin)||p.kelvin<=0||p.r<=0||p.g<=0||p.b<=0||(i&&p.kelvin<=t.temperatures[i-1].kelvin))throw std::runtime_error("Invalid native WB point ordering");}
   tables.push_back(std::move(t));
  }
  for(auto v:root["models"].toArray()){const auto o=v.toObject();models.push_back({uint32_t(o["id"].toDouble()),o["name"].toString(),o["selection"].toString(),strings(o["tables"].toArray())});}
  for(auto v:root["file_routes"].toArray()){const auto o=v.toObject();routes.push_back({o["factory"].toString(),o["class"].toString(),strings(o["makes"].toArray()),strings(o["models"].toArray()),o["table"].toString()});}
 }
};
const Catalog &catalog(){static const Catalog c;return c;}
bool same(const QString &a,const QString &b){return a.compare(b,Qt::CaseInsensitive)==0;}
bool contains(const QStringList &list,const QString &s){for(const auto &v:list)if(same(v,s))return true;return false;}
QStringList unique(QStringList x){x.removeDuplicates();return x;}
QStringList intersection(const QStringList &a,const QStringList &b){QStringList out;for(const auto &x:a)if(b.contains(x))out<<x;return unique(out);}
const IdProfile *byId(uint32_t id){for(const auto &p:catalog().models)if(p.id==id)return &p;return nullptr;}
const IdProfile *byName(const QString &name){for(const auto &p:catalog().models)if(same(p.name,name))return &p;return nullptr;}
QStringList fileTables(const QString &make,const QString &model){QStringList r;for(const auto &p:catalog().routes)if(contains(p.models,model)&&(make.isEmpty()||contains(p.makes,make)))r<<p.table;return unique(r);}
}
QJsonObject CameraWBModelResolution::report()const{
 QJsonObject o{{"resolved",resolved},{"color",color},{"variant_required",variantRequired},{"model",model},{"key",key},{"reason",reason},{"original_math_fixture_available",originalMathFixtureAvailable},{"source_sha256",catalog().source},{"whole_image_runtime_equivalence",false}};
 if(modelId)o["model_id"]=double(*modelId);if(const auto *t=cameraWBTableByKey(key)){o["named_function_va"]=t->namedFunctionVa;o["kelvin_function_va"]=t->kelvinFunctionVa;o["fixed_presets"]=int(t->named.size());o["kelvin_points"]=int(t->temperatures.size());}return o;
}
const CameraWBTable *cameraWBTableByKey(const QString &key){for(const auto &t:catalog().tables)if(t.key==key)return &t;return nullptr;}
CameraWBModelResolution resolveCameraWhiteBalanceModel(std::optional<uint32_t> id,const QString &modelText,const QString &make,const QString &fileModel){
 CameraWBModelResolution out;out.modelId=id;out.model=modelText;
 const bool explicitKey=modelText.startsWith("c1-wb:");
 if(explicitKey&&!cameraWBTableByKey(modelText)){out.reason="Unknown native WB table key";return out;}
 QString text=modelText;if(same(text,"H25"))text="H 25";
 const auto *p=id?byId(*id):byName(text);
 if(!id&&p)out.modelId=p->id;
 QStringList choices;
 if(p){out.model=p->name;choices=p->tables;if(choices.isEmpty()){out.reason="No native WB binding established for this model ID; another camera's table is not substituted";return out;}}
 else if(id){out.reason="Unknown Phase One model ID; native WB binding unavailable";return out;}
 if(explicitKey){
  if(p&&!choices.contains(modelText)){out.reason="Explicit WB key conflicts with model ID";return out;}
  choices=QStringList{modelText};
 }else if(!text.isEmpty()&&!p){choices=fileTables({},text);}
 else if(id&&!text.isEmpty()){
  const auto *named=byName(text);if(named&&!intersection(choices,named->tables).size()){out.reason="Model text conflicts with model ID WB binding";return out;}
 }
 if(!fileModel.isEmpty()){
  if(make.isEmpty()&&!p){out.reason="An original file Make is required with an unbound file Model";return out;}
  const auto fromFile=fileTables(make,fileModel);
  if(fromFile.isEmpty()){out.reason="Original file Make/Model has no exact native factory WB route";return out;}
  choices=p||explicitKey?intersection(choices,fromFile):fromFile;
  if(choices.isEmpty()){out.reason="Original file Make/Model conflicts with model WB binding";return out;}
 }
 choices=unique(choices);
 if(choices.size()!=1){out.variantRequired=choices.size()>1;out.reason=out.variantRequired?"Multiple original WB tables: supply the original file Make/Model or an explicitly resolved table key":"No native model WB route found";return out;}
 const auto *table=cameraWBTableByKey(choices.front());if(!table){out.reason="Native WB route points to missing table";return out;}
 out.key=table->key;out.resolved=true;out.color=table->color;
 out.originalMathFixtureAvailable=table->key=="c1-wb:0x180620bc0/0x1806210b0"||table->key=="c1-wb:0x180619100/0x180619420";
 out.reason=table->color?"Original model constants with shared native math; model-specific whole-image runtime remains unverified":"Native class supplies only dynamic shot WB, no chromatic factory presets; use monochrome handling";
 return out;
}
const CameraWBTable &requireCameraWBTable(const QString &model){const auto r=resolveCameraWhiteBalanceModel(std::nullopt,model);if(!r.resolved||!r.color)throw std::runtime_error(r.reason.toStdString());return *cameraWBTableByKey(r.key);}
QJsonObject cameraWhiteBalanceCatalogSummary(){int single=0,color=0,gray=0,ambiguous=0,unknown=0;for(const auto &p:catalog().models){if(p.tables.size()==1){++single;const auto *t=cameraWBTableByKey(p.tables.front());if(t&&t->color)++color;else ++gray;}else if(p.tables.size()>1)++ambiguous;else ++unknown;}return {{"registered_models",int(catalog().models.size())},{"single_model_table_pairs",single},{"color_models",color},{"monochrome_or_no_chromatic_presets",gray},{"variant_models",ambiguous},{"unresolved_models",unknown},{"unique_table_pairs",int(catalog().tables.size())},{"file_factory_routes",int(catalog().routes.size())},{"source_sha256",catalog().source}};}

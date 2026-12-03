#include "../qt/white_balance.h"
#include <QCoreApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <iostream>
#include <cmath>
#include <stdexcept>
static void check(bool x,const char *s){if(!x)throw std::runtime_error(s);}
template<class F>static bool rejects(F f){try{f();return false;}catch(const std::exception&){return true;}}
int main(int argc,char **argv){QCoreApplication app(argc,argv);try{
 check(argc==2,"Supply original PE extracted wb-device-model-bindings.json");
 const auto summary=cameraWhiteBalanceCatalogSummary();
 check(summary["registered_models"].toInt()==60,"Wrong source model count");
 check(summary["single_model_table_pairs"].toInt()==47,"Wrong model binding count");
 check(summary["color_models"].toInt()==43,"Wrong chromatic table count");
 check(summary["monochrome_or_no_chromatic_presets"].toInt()==4,"Wrong grayscale/no-preset table count");
 check(summary["variant_models"].toInt()==1&&summary["unresolved_models"].toInt()==12,"Unknown/variant stages conflated");
 check(summary["file_factory_routes"].toInt()==45&&summary["unique_table_pairs"].toInt()==28,"Wrong native factory/table count");
 QFile f(argv[1]);check(f.open(QIODevice::ReadOnly),"Missing original table fixture");const auto original=QJsonDocument::fromJson(f.readAll()).object();int checked=0,presets=0,autoCases=0;
 for(auto v:original["models"].toArray()){
  const auto m=v.toObject();const auto id=uint32_t(m["model_id"].toDouble());const auto r=resolveCameraWhiteBalanceModel(id,m["model"].toString());
  if(m["selection"].toString()=="not-established"){check(!r.resolved,"Unknown model silently assigned a table");continue;}
  if(m["selection"].toString().startsWith("requires-")){check(!r.resolved&&r.variantRequired,"P30 variant guessed from marketing ID");continue;}
  check(r.resolved,"Missing original single model route");++checked;
  if(m["named"].toObject().isEmpty()){
   check(!r.color,"Class with only dynamic shot entry was treated as ordinary chromatic WB");
   check(rejects([&]{cameraWhiteBalancePreset(r.key,"daylight");}),"Monochrome/no-preset model received daylight");
   check(rejects([&]{cameraTemperatureTint(r.key,5000,0);}),"Monochrome/no-preset model received LP Kelvin");
   WhiteBalanceOptions o;o.cameraModel=r.key;check(rejects([&]{estimateWhiteBalance(std::vector<std::array<float,3>>(144,{1000,1000,1000}),12,12,65535,o);}),"Small-grid Auto bypassed monochrome guard");continue;
  }
  check(r.color,"Color model rejected");const auto names=cameraWhiteBalancePresets(r.key);const auto expected=m["named"].toObject();check(names.size()==expected.size(),"Wrong native preset enumeration");
  for(auto i=expected.begin();i!=expected.end();++i){check(names.contains(i.key()),"Native label missing");const auto g=cameraWhiteBalancePreset(r.key,i.key());const auto e=i.value().toArray();for(int c=0;c<3;++c)check(std::abs(g[c]-e[c].toDouble())<1e-6,"Preset differs from source PE constants");++presets;}
  const auto *table=cameraWBTableByKey(r.key);check(table&&int(table->temperatures.size())==m["kelvin_fixpoints"].toArray().size(),"Native endpoint lost");
  const auto k=cameraTemperatureTint(r.key,5000,0);const auto t=cameraGainsToTemperatureTint(r.key,k);check(std::isfinite(k[0])&&std::isfinite(k[2])&&k[0]>0&&k[2]>0&&std::isfinite(t[0])&&std::isfinite(t[1]),"Invalid model Kelvin output");
  const auto day=cameraWhiteBalancePreset(r.key,"daylight");std::vector<std::array<float,3>> grid;for(int y=0;y<100;++y)for(int x=0;x<120;++x){const float level=2000+95*x+70*y;grid.push_back({level/day[0],level,level/day[2]});}
  WhiteBalanceOptions options;options.cameraModel=r.key;options.referenceGains=day;const auto out=estimateWhiteBalance(grid,120,100,65535,options);check(std::isfinite(out.gains[0])&&out.gains[0]>0&&std::isfinite(out.gains[2])&&out.gains[2]>0,"Invalid model Auto result");
  if(!r.originalMathFixtureAvailable)check(out.method.endsWith("runtime-unverified"),"Unverified model Auto claimed fixture validation");++autoCases;
 }
 check(checked==47&&autoCases==43,"Incomplete model coverage fixture");
 const auto ordinary=resolveCameraWhiteBalanceModel(0x53,"P30","Phase One","P30"),batch0=resolveCameraWhiteBalanceModel(0x53,"P30","Phase One","P 30 CM00");
 check(ordinary.resolved&&batch0.resolved&&ordinary.key!=batch0.key,"Original P30 model variant not selected");
 check(std::abs(cameraWhiteBalancePreset(ordinary.key,"daylight")[0]-2.17f)<1e-6&&std::abs(cameraWhiteBalancePreset(batch0.key,"daylight")[0]-3.57f)<1e-6,"Wrong P30 variant constants");
 check(!resolveCameraWhiteBalanceModel(0x53,"P30").resolved,"P30 guessed without original file Model");
 check(!resolveCameraWhiteBalanceModel(std::nullopt,"","Phase One","Phase One Camera").resolved,"Ambiguous H20/H25 string guessed");
 check(!resolveCameraWhiteBalanceModel(0x50,"P25").resolved,"Conflicting known ID/name ignored");
 check(!resolveCameraWhiteBalanceModel(0x9999,"H25").resolved,"Unknown ID overridden by familiar name");
 check(rejects([]{cameraTemperatureTint("unrecognised",5500);}),"Unknown model received LP curve");
 const auto iq240=resolveCameraWhiteBalanceModel(0x73,"IQ240"),iq140=resolveCameraWhiteBalanceModel(0x70,"IQ140");check(iq240.resolved&&iq240.key==iq140.key,"Actual shared IQ140/240 vtable not preserved");
 const auto credo=resolveCameraWhiteBalanceModel(0x200080,"Credo 50");check(credo.resolved&&std::abs(cameraWhiteBalancePreset(credo.key,"daylight")[0]-2.75f)<1e-6,"Credo factory alias table wrong");
 const auto m18=resolveCameraWhiteBalanceModel(0x100062,"M18");check(m18.resolved&&std::abs(cameraWhiteBalancePreset(m18.key,"daylight")[0]-2.48f)<1e-6,"Mamiya factory alias table wrong");
 WhiteBalanceOptions defaultP25;defaultP25.cameraModel="P25";
 const auto fallbackP25=estimateWhiteBalance(std::vector<std::array<float,3>>(144,{0,0,0}),12,12,65535,defaultP25);check(std::abs(fallbackP25.gains[0]-2.85f)<1e-6f,"Missing reference silently used LP daylight on P25");
 WhiteBalanceOptions explicitP25=defaultP25;explicitP25.referenceGainsSpecified=true;
 const auto specified=estimateWhiteBalance(std::vector<std::array<float,3>>(144,{0,0,0}),12,12,65535,explicitP25);check(std::abs(specified.gains[0]-1.268546f)<1e-6f,"Explicit reference overridden");
 WhiteBalanceOptions unknownGeneric;unknownGeneric.cameraModel="unmodelled";unknownGeneric.method="gray-world";
 const auto generic=estimateWhiteBalance(std::vector<std::array<float,3>>(144,{0,0,0}),12,12,65535,unknownGeneric);check(generic.gains==std::array<float,3>{1,1,1},"Unknown generic fallback used LP WB");
 const auto *h25=cameraWBTableByKey(resolveCameraWhiteBalanceModel(0x50,"H25").key);check(h25&&h25->temperatures.size()==11&&h25->temperatures.back().kelvin==20000,"H25 20000K endpoint missing");
 std::cout<<"{\"models_checked\":"<<checked<<",\"presets_checked\":"<<presets<<",\"model_auto_cases\":"<<autoCases<<",\"catalog\":"<<QJsonDocument(summary).toJson(QJsonDocument::Compact).constData()<<",\"passed\":true}\n";
 return 0;
 }catch(const std::exception&e){std::cerr<<e.what()<<"\n";return 1;}}

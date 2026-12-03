// Exercise the production EGLFS preview/picker with an existing H25 JPEG.
// --render is delegated to the production entry point, including the GPU path.
#define main phaseoneApplicationMain
#include "../qt/main.cpp"
#undef main
int main(int argc,char **argv){
 for(int i=1;i<argc;++i)if(QString::fromLocal8Bit(argv[i])=="--render")return phaseoneApplicationMain(argc,argv);
 QApplication app(argc,argv);if(argc!=2)return 2;
 Viewer viewer;viewer.setAutomatic(false);viewer.show();viewer.showPreview(QString::fromLocal8Bit(argv[1]));
 auto *preview=static_cast<PreviewLabel*>(viewer.findChild<QLabel*>("preview"));
 auto *neutral=viewer.findChild<QPushButton*>("pickNeutral");
 QTimer step;int n=0;QObject::connect(&step,&QTimer::timeout,&app,[&]{
  std::cout<<"h25-ui-stress step="<<n<<std::endl;
  if(n<20){neutral->click();preview->endPick();preview->update();}
  else if(n<24){neutral->click();preview->endPick();if(preview->picked)preview->picked(preview->rect().center());}
  else{viewer.close();app.quit();}
  ++n;if(n==20)step.setInterval(9000);
 });step.start(250);return app.exec();
}

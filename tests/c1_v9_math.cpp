#include "../qt/c1_v9_math.h"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <fstream>
#include <iostream>
// Fixture is produced by original FilmV9 -> GetYf and Gamma_REF machine code.
// Supply evidence/c1-color/engine900-film-20261028/native-film-gamma-result.txt.
int main(int argc,char**argv){
 assert(argc==2);std::ifstream input(argv[1]);assert(input);
 int mode,index,channel,count=0;float x,film,independentSpline,gamma;
 float filmError=0,gammaError=0;bool negative=false,over=false;
 while(input>>mode>>index>>channel>>x>>film>>independentSpline>>gamma){
  assert(film==independentSpline);
  filmError=std::max(filmError,std::abs(c1V9LightPhaseFilm(x)-film));
  gammaError=std::max(gammaError,std::abs(c1V9Gamma(film,mode!=0)-gamma));
  if(x<0){negative=true;assert(c1V9LightPhaseFilm(x)<0);assert(c1V9Gamma(film,mode!=0)==0);}
  if(x>1){over=true;assert(c1V9LightPhaseFilm(x)>1);assert(c1V9Gamma(film,mode!=0)>1);}
  ++count;
 }
 assert(count==582&&negative&&over);assert(filmError<=1.2e-7f&&gammaError<=1.2e-7f);
 std::cout<<"Original V9 fixtures: "<<count<<", film max error "<<filmError<<", gamma max error "<<gammaError<<"\n";
}

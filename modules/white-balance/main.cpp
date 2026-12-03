#include "wb_service.h"
#include <QCoreApplication>
#include <QFile>
#include <QJsonDocument>
#include <QJsonParseError>
#include <cstdio>
#include <exception>
#include <stdexcept>

int main(int argc,char **argv){
 QCoreApplication app(argc,argv);
 try{
  QFile input;if(!input.open(stdin,QIODevice::ReadOnly))throw std::runtime_error("Cannot open stdin");
  const auto bytes=input.read(1024*1024+1);if(bytes.size()>1024*1024)throw std::runtime_error("Request exceeds 1 MiB");
  QJsonParseError error;const auto request=QJsonDocument::fromJson(bytes,&error);
  if(error.error!=QJsonParseError::NoError||!request.isObject())throw std::runtime_error("Expected one JSON request object on stdin");
  const auto result=QJsonDocument(processWhiteBalanceRequest(request.object())).toJson(QJsonDocument::Compact);
  std::fwrite(result.constData(),1,size_t(result.size()),stdout);std::fputc('\n',stdout);return 0;
 }catch(const std::exception &error){
  const auto message=QJsonDocument(QJsonObject{{"schema_version",1},{"error",QString::fromUtf8(error.what())}}).toJson(QJsonDocument::Compact);
  std::fwrite(message.constData(),1,size_t(message.size()),stdout);std::fputc('\n',stdout);return 1;
 }
}

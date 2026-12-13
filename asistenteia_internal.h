#ifndef ASISTENTEIA_INTERNAL_H
#define ASISTENTEIA_INTERNAL_H

#include "asistenteia.h"
#include "base_datos.h"
#include "conexion.h"
#include "configuracion.h"
#include "indexadorembeddings.h"
#include "syncmanager.h"

#include <QCoreApplication>
#include <QDate>
#include <QDebug>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSet>
#include <QSettings>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QSqlRecord>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <algorithm>
#include <atomic>
#include <functional>

extern Configuracion *conf;

// Estructuras y utilidades internas compartidas entre las unidades de
// compilación de AsistenteIA (núcleo, SQL y herramientas por dominio).
struct TiendaDisponibleIA {
  int id = 0;
  QString nombre;
};

struct AreaSaludNatural {
  int id = 0;
  QString categoria;
  QStringList detonantes;
  QStringList terminosClave;
};

QList<TiendaDisponibleIA> obtenerTiendasDisponibles();
QList<int> resolverIdsTiendasFiltro(const QString &tiendaFiltro);
int resolverIdTiendaFiltro(const QString &tiendaFiltro);
QString detectarNombreTiendaEnTexto(const QString &texto);
QString limpiarTextoHtml(const QString &html, int maxLongitud = 450);
QStringList resolverConexiones(const QString &tiendaFiltro);
QList<AreaSaludNatural> obtenerConocimientoFitoterapia();

#endif // ASISTENTEIA_INTERNAL_H

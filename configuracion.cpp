#include "configuracion.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QHostInfo>
#include <QNetworkInterface>
#include <QSet>
#include <QSettings>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QStandardPaths>

Configuracion::Configuracion() {
  usarPreciosLocales = false;
  rol = -1;
  usuario = "";
}

Configuracion::~Configuracion() {}

QStringList Configuracion::getNombreConexiones() { return nombreconexiones; }

void Configuracion::setNombreconexiones(QStringList conn) {
  nombreconexiones = conn;
}

QStringList Configuracion::getNombreConexionesActivas() {
  return nombreconexionesActivas;
}

void Configuracion::setNombreConexionesActivas(QStringList conn) {
  nombreconexionesActivas = conn;
}

QString Configuracion::getConexionMaster() { return conexionMaster; }

void Configuracion::setConexionMaster(QString conn) { conexionMaster = conn; }

QString Configuracion::getConexionLocal() { return conexionLocal; }

void Configuracion::setConexionLocal(QString conn) { conexionLocal = conn; }

QString Configuracion::getConexionCommon() {
  // Las tablas comunes (Artículos, Clientes, Familias) ya se sincronizan 
  // via SyncManager, por lo que siempre usamos la conexión local para evitar latencia.
  return conexionLocal;
}

bool Configuracion::getUsarPreciosLocales() { return usarPreciosLocales; }

void Configuracion::setUsarPreciosLocales(bool value) { usarPreciosLocales = value; }

/**
 * @brief Obtiene el identificador único de la tienda local actual.
 * 1) Consulta la fila donde local = 1 en la tabla 'tiendas'.
 * 2) Si ninguna fila tiene local = 1, busca por [Local] nombreTienda de tienda.ini.
 * 3) Como tercer nivel, compara con la IP del host de BD o las interfaces de red locales.
 * @return ID de la tienda local (1 por defecto si no se puede determinar).
 */
int Configuracion::getIdTienda() {
  QString conn = conexionLocal.isEmpty() ? "DB" : conexionLocal;
  QSqlDatabase db = QSqlDatabase::database(conn);
  if (!db.isOpen()) {
    return 1;
  }

  // Si en Login se seleccionó una tienda remota cuyo nombre es conn (distinto de "DB"),
  // devolver directamente el ID de esa tienda por su nombre.
  if (conn.compare("DB", Qt::CaseInsensitive) != 0) {
    QSqlQuery qRem(db);
    qRem.prepare("SELECT id FROM tiendas WHERE LOWER(TRIM(nombre)) = LOWER(TRIM(?)) LIMIT 1");
    qRem.addBindValue(conn);
    if (qRem.exec() && qRem.first()) {
      return qRem.value(0).toInt();
    }
  }

  QSqlQuery q(db);
  if (q.exec("SELECT id FROM tiendas WHERE local = 1 LIMIT 1") && q.first()) {
    return q.value(0).toInt();
  }

  // Fallback 1: buscar por [Local] nombreTienda definido en tienda.ini
  QSettings s(rutaIniConexion(), QSettings::IniFormat);
  QString nombreIni = s.value("Local/nombreTienda", "").toString().trimmed();
  if (!nombreIni.isEmpty()) {
    QSqlQuery qNom(db);
    qNom.prepare("SELECT id FROM tiendas WHERE LOWER(TRIM(nombre)) = LOWER(TRIM(?)) LIMIT 1");
    qNom.addBindValue(nombreIni);
    if (qNom.exec() && qNom.first()) {
      return qNom.value(0).toInt();
    }
  }

  // Fallback 2: comparar con el host de la conexión o las IPs de red de este equipo
  QSet<QString> ipsCandidatas;
  QString dbHost = db.hostName().trimmed();
  if (!dbHost.isEmpty() && dbHost != "localhost" && dbHost != "127.0.0.1" && dbHost != "::1") {
    ipsCandidatas.insert(dbHost);
  }
  for (const QHostAddress &addr : QNetworkInterface::allAddresses()) {
    if (!addr.isLoopback()) {
      ipsCandidatas.insert(addr.toString().trimmed());
    }
  }
  if (!ipsCandidatas.isEmpty() && q.exec("SELECT id, ip FROM tiendas")) {
    while (q.next()) {
      int idT = q.value(0).toInt();
      QString ipT = q.value(1).toString().trimmed();
      if (idT > 0 && !ipT.isEmpty() && ipsCandidatas.contains(ipT)) {
        return idT;
      }
    }
  }

  return 1;
}

/**
 * @brief Indica si la tienda actual está marcada como principal (`master = 1`) en la tabla `tiendas`.
 *        Se utiliza para restringir por defecto la gestión y notificación de pedidos online.
 */
bool Configuracion::esTiendaPrincipal() {
  const QString conn = conexionLocal.isEmpty() ? QStringLiteral("DB") : conexionLocal;
  QSqlDatabase db = QSqlDatabase::database(conn);
  if (!db.isValid() || !db.isOpen()) {
    return false;
  }

  const int idTienda = getIdTienda();
  QSqlQuery q(db);
  q.prepare("SELECT COALESCE(master, 0) FROM tiendas WHERE id = ? LIMIT 1");
  q.addBindValue(idTienda);
  if (q.exec() && q.first()) {
    return (q.value(0).toInt() != 0);
  }
  return false;
}

/**
 * @brief Determina si esta instancia se ejecuta en el puesto principal de la tienda.
 *
 * Es puesto principal únicamente cuando:
 *  1) La conexión activa es la conexión por defecto "DB" (no se ha conmutado a una tienda remota en Login).
 *  2) El host de la base de datos "DB" reside en esta misma máquina (localhost, 127.0.0.1, ::1,
 *     el hostname local o una IP perteneciente a las interfaces de red locales de este ordenador).
 *
 * Los TPVs secundarios de una misma tienda (que apuntan por red al MariaDB del TPV principal)
 * devuelven false para no duplicar SyncManager ni recrear triggers sobre la BD principal.
 */
bool Configuracion::esPuestoPrincipal() const {
  QString conn = conexionLocal.isEmpty() ? "DB" : conexionLocal;
  if (conn.compare("DB", Qt::CaseInsensitive) != 0) {
    return false;
  }

  QSqlDatabase db = QSqlDatabase::database(conn);
  QString host = db.hostName().trimmed();
  if (host.isEmpty()) {
    QSettings s(rutaIniConexion(), QSettings::IniFormat);
    host = s.value("BaseDatos/host", "localhost").toString().trimmed();
  }

  if (host.isEmpty() ||
      host.compare("localhost", Qt::CaseInsensitive) == 0 ||
      host == "127.0.0.1" ||
      host == "::1" ||
      host.compare(QHostInfo::localHostName(), Qt::CaseInsensitive) == 0) {
    return true;
  }

  // Comprobar si la IP configurada en [BaseDatos] host pertenece a una interfaz local de esta máquina
  for (const QHostAddress &addr : QNetworkInterface::allAddresses()) {
    if (addr.toString().trimmed() == host) {
      return true;
    }
  }

  return false;
}

QString Configuracion::getUsuario() { return usuario; }

void Configuracion::setUsuario(QString user) { usuario = user; }

int Configuracion::getRol() { return rol; }

/**
 * @brief Establece el rol del usuario y recarga los permisos asociados.
 *
 * Al cambiar de rol se vacían los permisos anteriores y se cargan los
 * del nuevo rol desde la base de datos. Si el rol es negativo (sin sesión),
 * el gestor queda vacío → todo denegado.
 */
void Configuracion::setRol(int nuevoRol) {
  rol = nuevoRol;
  // Recargar permisos del nuevo rol desde la BD
  m_permisos.cargarPermisos(rol, conexionLocal);
}

/**
 * @brief Devuelve puntero al gestor de permisos para consultas rápidas.
 * @return Puntero al GestorPermisos embebido (no es null).
 */
GestorPermisos *Configuracion::permisos() { return &m_permisos; }

/**
 * @brief Determina el directorio raíz compartido de la instalación.
 *
 * Prioriza el directorio donde reside el ejecutable si contiene tienda.ini o la carpeta imagenes/.
 * Si no, comprueba si existe la instalación global en /opt/tienda.
 */
QString Configuracion::rutaDirectorioBase() {
  const QString appDir = QCoreApplication::applicationDirPath();
  if (QFile::exists(appDir + "/tienda.ini") ||
      QDir(appDir + "/imagenes").exists() ||
      appDir.startsWith("/opt/tienda")) {
    return appDir;
  }
  if (QDir("/opt/tienda").exists() &&
      (QFile::exists("/opt/tienda/tienda.ini") || QDir("/opt/tienda/imagenes").exists())) {
    return QStringLiteral("/opt/tienda");
  }
  return appDir;
}

/**
 * @brief Devuelve la ruta absoluta al archivo tienda.ini global compartido.
 * Busca en el directorio base, junto al ejecutable, en build/ o en /opt/tienda/tienda.ini.
 */
QString Configuracion::rutaIniGlobal() {
  const QString appDir = QCoreApplication::applicationDirPath();
  const QStringList candidatas = {
      appDir + "/tienda.ini",
      rutaDirectorioBase() + "/tienda.ini",
      "/opt/tienda/tienda.ini",
      appDir + "/build/tienda.ini",
      appDir + "/../tienda.ini"
  };

  for (const QString &ruta : candidatas) {
    QFileInfo fi(ruta);
    if (fi.exists() && fi.isReadable()) {
      return fi.absoluteFilePath();
    }
  }
  return rutaDirectorioBase() + "/tienda.ini";
}

/**
 * @brief Devuelve la ruta absoluta al archivo tienda.ini personal del usuario de Linux (~/.config/Ladis/tienda.ini).
 * Garantiza que el directorio padre (~/.config/Ladis) exista.
 */
QString Configuracion::rutaIniUsuario() {
  QString configDir = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
  if (configDir.isEmpty()) {
    configDir = QDir::homePath() + "/.config";
  }
  QDir dir(configDir + "/Ladis");
  if (!dir.exists()) {
    dir.mkpath(".");
  }
  return dir.filePath("tienda.ini");
}

/**
 * @brief Indica si el usuario actual de Linux tiene definida una conexión [BaseDatos] propia.
 */
bool Configuracion::tieneConexionPorUsuario() {
  const QString userIni = rutaIniUsuario();
  if (!QFile::exists(userIni)) {
    return false;
  }
  QSettings s(userIni, QSettings::IniFormat);
  return !s.value("BaseDatos/usuario", "").toString().trimmed().isEmpty();
}

/**
 * @brief Devuelve el archivo tienda.ini del que se debe leer la conexión local ([BaseDatos] / [Local]).
 * Si el usuario tiene su propia configuración en ~/.config/Ladis/tienda.ini, la prioriza;
 * si no, utiliza el archivo global compartido (/opt/tienda/tienda.ini).
 */
QString Configuracion::rutaIniConexion() {
  if (tieneConexionPorUsuario()) {
    return rutaIniUsuario();
  }
  return rutaIniGlobal();
}

/**
 * @brief Devuelve la ruta del archivo tienda.ini donde guardar modificaciones de configuración.
 * Intenta usar rutaIniGlobal() si es escribible; en caso contrario usa rutaIniUsuario().
 */
QString Configuracion::rutaIniEscritura() {
  const QString globalIni = rutaIniGlobal();
  QSettings testWrite(globalIni, QSettings::IniFormat);
  if (testWrite.isWritable()) {
    return globalIni;
  }
  return rutaIniUsuario();
}

/**
 * @brief Devuelve la ruta del archivo tienda.ini del que leer una clave o sección.
 * Si la clave existe en rutaIniUsuario(), prioriza el archivo del usuario (donde se guardan
 * los cambios cuando /opt/tienda/tienda.ini no tiene permisos de escritura); en caso contrario
 * devuelve rutaIniGlobal().
 */
QString Configuracion::rutaIniLectura(const QString &clave) {
  const QString userIni = rutaIniUsuario();
  const QString globalIni = rutaIniGlobal();
  if (QFile::exists(userIni)) {
    if (!clave.isEmpty()) {
      QSettings sUser(userIni, QSettings::IniFormat);
      if (sUser.contains(clave) || !sUser.childKeys().isEmpty()) {
        if (sUser.contains(clave)) {
          return userIni;
        }
      }
    } else if (!QFile::exists(globalIni)) {
      return userIni;
    }
  }
  return globalIni;
}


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
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSet>
#include <QSettings>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QSqlRecord>
#include <QUrl>
#include <algorithm>
#include <atomic>
#include <functional>

extern Configuracion *conf;

namespace {
// Estructura ligera para mapear tiendas configuradas en la BD sin hardcodear IDs ni nombres
struct TiendaDisponibleIA {
  int id = 0;
  QString nombre;
};

/**
 * @brief Consulta las tiendas registradas en BD (priorizando la nube si está abierta).
 */
QList<TiendaDisponibleIA> obtenerTiendasDisponibles() {
  QList<TiendaDisponibleIA> resultado;
  QSqlDatabase db;
  if (QSqlDatabase::contains(SyncManager::CONEXION_NUBE) &&
      QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen()) {
    db = QSqlDatabase::database(SyncManager::CONEXION_NUBE);
  } else {
    QString conn = conf ? conf->getConexionLocal() : "DB";
    if (conn.isEmpty() || !QSqlDatabase::contains(conn))
      conn = "DB";
    if (QSqlDatabase::contains(conn) && QSqlDatabase::database(conn).isOpen())
      db = QSqlDatabase::database(conn);
  }
  if (!db.isOpen())
    return resultado;

  QSqlQuery q(db);
  if (q.exec("SELECT id, nombre FROM tiendas WHERE id > 0 ORDER BY id ASC")) {
    while (q.next()) {
      TiendaDisponibleIA t;
      t.id = q.value("id").toInt();
      t.nombre = q.value("nombre").toString().trimmed();
      if (t.id > 0 && !t.nombre.isEmpty())
        resultado.append(t);
    }
  }
  return resultado;
}

/**
 * @brief Resuelve dinámicamente uno o varios IDs de tienda a partir del filtro recibido.
 */
QList<int> resolverIdsTiendasFiltro(const QString &tiendaFiltro) {
  QList<int> ids;
  const QString tNorm = tiendaFiltro.trimmed().toLower();
  if (tNorm.isEmpty() || tNorm == "todas" || tNorm == "all" || tNorm == "red")
    return ids;

  const int idLocal = (conf && conf->getIdTienda() > 0) ? conf->getIdTienda() : 0;
  if ((tNorm == "local" || tNorm.contains("esta tienda") ||
       tNorm.contains("mi tienda")) &&
      idLocal > 0) {
    ids.append(idLocal);
    return ids;
  }

  bool esNumero = false;
  const int idNum = tNorm.toInt(&esNumero);
  if (esNumero && idNum > 0) {
    ids.append(idNum);
    return ids;
  }

  const QList<TiendaDisponibleIA> tiendas = obtenerTiendasDisponibles();
  const QStringList tokens =
      tNorm.split(QRegularExpression("[,;/\\s]+"), Qt::SkipEmptyParts);

  for (const TiendaDisponibleIA &t : tiendas) {
    const QString nLow = t.nombre.toLower();
    if (nLow.contains(tNorm) || tNorm.contains(nLow)) {
      if (!ids.contains(t.id))
        ids.append(t.id);
      continue;
    }
    for (const QString &tok : tokens) {
      if (tok.length() >= 3 && tok != "tienda" && tok != "sucursal" &&
          nLow.contains(tok)) {
        if (!ids.contains(t.id))
          ids.append(t.id);
        break;
      }
    }
  }

  // Fallback si se especificó "local" o "sucursal" genérico sin nombre concreto
  if (ids.isEmpty() && (tNorm.contains("local") || tNorm.contains("sucursal")) &&
      idLocal > 0) {
    ids.append(idLocal);
  }
  return ids;
}

/**
 * @brief Resuelve un único ID de tienda a partir del filtro (0 = todas/no coincide).
 */
int resolverIdTiendaFiltro(const QString &tiendaFiltro) {
  const QList<int> ids = resolverIdsTiendasFiltro(tiendaFiltro);
  return ids.isEmpty() ? 0 : ids.first();
}

/**
 * @brief Detecta en texto libre el nombre de alguna tienda registrada en BD.
 */
QString detectarNombreTiendaEnTexto(const QString &texto) {
  const QString txtLow = texto.trimmed().toLower();
  if (txtLow.isEmpty())
    return QString();

  const QList<TiendaDisponibleIA> tiendas = obtenerTiendasDisponibles();
  for (const TiendaDisponibleIA &t : tiendas) {
    if (txtLow.contains(t.nombre.toLower()))
      return t.nombre;
  }
  if (txtLow.contains("esta tienda") || txtLow.contains("mi tienda"))
    return QStringLiteral("local");
  return QString();
}
} // namespace

/**
 * @brief Constructor de AsistenteIA.
 * Carga los parámetros configurados en tienda.ini e inicializa el gestor de
 * red.
 */
AsistenteIA::AsistenteIA(QObject *parent)
    : QObject(parent), m_netManager(new QNetworkAccessManager(this)),
      m_procesando(false), m_profundidadToolCalls(0), m_tiempoInicioMs(0),
      m_ultimoLogId(0) {
  // Cargar configuración de Ollama desde tienda.ini (escritura > global)
  QString iniPath = Configuracion::rutaIniLectura("Ollama/url");
  QSettings settings(iniPath, QSettings::IniFormat);
  settings.beginGroup("Ollama");
  m_baseUrl =
      settings.value("url", "http://localhost:11434").toString().trimmed();
  if (m_baseUrl.isEmpty()) {
    m_baseUrl = "http://localhost:11434";
  }
  settings.endGroup();

  // Obtener modelo centralizado (desde Nube / Local / tienda.ini)
  m_modelo = obtenerModeloCentralizado();

  // Asegurar existencia de tabla de logs de peticiones y evaluaciones
  asegurarTablaLogs();

  // Inicializar historial con mensaje de sistema contextual
  limpiarHistorial();
}

/**
 * @brief Destructor de AsistenteIA.
 */
AsistenteIA::~AsistenteIA() {}

void AsistenteIA::setBaseUrl(const QString &url) {
  m_baseUrl = url.trimmed();
  if (m_baseUrl.endsWith("/")) {
    m_baseUrl.chop(1);
  }
}

QString AsistenteIA::baseUrl() const { return m_baseUrl; }

/**
 * @brief Descarga un modelo específico de la memoria VRAM/RAM de Ollama
 * enviando keep_alive = 0.
 * @param nombreModelo Nombre del modelo a descargar (ej. "llama3.1:8b").
 */
void AsistenteIA::descargarModelo(const QString &nombreModelo) {
  QString mod = nombreModelo.trimmed();
  if (mod.isEmpty())
    return;

  QString endpoint = m_baseUrl + "/api/generate";
  QNetworkRequest req((QUrl(endpoint)));
  req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");

  QJsonObject obj;
  obj["model"] = mod;
  obj["keep_alive"] = 0;

  QByteArray body = QJsonDocument(obj).toJson(QJsonDocument::Compact);
  QNetworkReply *reply = m_netManager->post(req, body);
  connect(reply, &QNetworkReply::finished, reply, &QNetworkReply::deleteLater);
  qDebug() << "AsistenteIA: Solicitada descarga de VRAM del modelo:" << mod;
}

/**
 * @brief Consulta /api/ps y descarga todos los modelos que estén actualmente
 * ocupando memoria en Ollama.
 */
void AsistenteIA::descargarModelosEnMemoria() {
  QString endpoint = m_baseUrl + "/api/ps";
  QNetworkRequest req((QUrl(endpoint)));
  QNetworkReply *reply = m_netManager->get(req);
  connect(reply, &QNetworkReply::finished, this, [this, reply]() {
    reply->deleteLater();
    if (reply->error() != QNetworkReply::NoError)
      return;
    QJsonDocument doc = QJsonDocument::fromJson(reply->readAll());
    if (!doc.isObject())
      return;
    QJsonArray models = doc.object().value("models").toArray();
    for (const QJsonValue &v : models) {
      QString name = v.toObject().value("name").toString();
      if (!name.isEmpty()) {
        descargarModelo(name);
      }
    }
  });
}

/**
 * @brief Establece el nuevo modelo de IA.
 * Si el modelo anterior es diferente, solicita su descarga de la memoria VRAM
 * antes de cambiar.
 */
void AsistenteIA::setModelo(const QString &modelo) {
  QString nuevo = modelo.trimmed();
  if (!m_modelo.isEmpty() && m_modelo != nuevo) {
    descargarModelo(m_modelo);
  }
  m_modelo = nuevo;
}

QString AsistenteIA::modelo() const { return m_modelo; }

/**
 * @brief Asegura la existencia de la tabla ia_config y el resto de tablas IA
 * delegando en baseDatos::crearTablasIA.
 */
void AsistenteIA::asegurarTablaIaConfig() {
  QString conn = conf ? conf->getConexionLocal() : "DB";
  if (conn.isEmpty() || !QSqlDatabase::contains(conn))
    conn = "DB";
  if (QSqlDatabase::contains(conn)) {
    QSqlDatabase dbLocal = QSqlDatabase::database(conn);
    baseDatos::crearTablasIA(dbLocal);
  }
}

/**
 * @brief Obtiene el modelo de IA centralizado guardado en la base de datos
 * local o en tienda.ini como fallback.
 */
QString AsistenteIA::obtenerModeloCentralizado() {
  asegurarTablaIaConfig();

  QString modelo;

  // 1. Consultar en la base de datos local (Offline-first, sincronizada por
  // SyncManager)
  QString conn = conf ? conf->getConexionLocal() : "DB";
  if (conn.isEmpty() || !QSqlDatabase::contains(conn))
    conn = "DB";
  if (QSqlDatabase::contains(conn)) {
    QSqlDatabase dbLocal = QSqlDatabase::database(conn);
    if (dbLocal.isOpen()) {
      QSqlQuery qLocal(dbLocal);
      if (qLocal.exec("SELECT modelo FROM ia_config WHERE id = 1 LIMIT 1") &&
          qLocal.next()) {
        modelo = qLocal.value(0).toString().trimmed();
      }
    }
  }

  // 2. Si no se halló registro en BD, leer de tienda.ini como respaldo
  if (modelo.isEmpty()) {
    QString iniPath = Configuracion::rutaIniLectura("Ollama/modelo");
    QSettings settings(iniPath, QSettings::IniFormat);
    settings.beginGroup("Ollama");
    modelo = settings.value("modelo", "qwen3:14b-64k").toString().trimmed();
    settings.endGroup();
    if (modelo.isEmpty()) {
      modelo = "qwen3:14b-64k";
    }
  }

  return modelo;
}

/**
 * @brief Guarda el modelo de IA centralizado en la base de datos local
 * (propagado vía SyncManager) y en tienda.ini. Solo se permite la modificación
 * si el usuario actual tiene privilegios de Administrador (rol == 0).
 */
bool AsistenteIA::guardarModeloCentralizado(const QString &nuevoModelo) {
  QString mod = nuevoModelo.trimmed();
  if (mod.isEmpty())
    return false;

  // Control de seguridad: Requerir privilegios de Administrador (Rol 0)
  if (!conf || conf->getRol() != 0) {
    qWarning() << "AsistenteIA: Intento no autorizado de cambiar el modelo "
                  "central de IA. Se requiere Administrador (Rol 0).";
    return false;
  }

  asegurarTablaIaConfig();

  // Guardar en la base de datos local (SyncManager se encarga de subir el
  // cambio a la nube)
  QString conn = conf ? conf->getConexionLocal() : "DB";
  if (conn.isEmpty() || !QSqlDatabase::contains(conn))
    conn = "DB";
  bool guardadoLocal = false;
  if (QSqlDatabase::contains(conn)) {
    QSqlDatabase dbLocal = QSqlDatabase::database(conn);
    if (dbLocal.isOpen()) {
      QSqlQuery q(dbLocal);
      if (dbLocal.driverName().contains("SQLITE", Qt::CaseInsensitive)) {
        q.prepare("INSERT OR REPLACE INTO ia_config (id, modelo) VALUES (1, "
                  ":modelo)");
        q.bindValue(":modelo", mod);
      } else {
        q.prepare("INSERT INTO ia_config (id, modelo) VALUES (1, :modelo) "
                  "ON DUPLICATE KEY UPDATE modelo = :modeloUpdate");
        q.bindValue(":modelo", mod);
        q.bindValue(":modeloUpdate", mod);
      }
      guardadoLocal = q.exec();
    }
  }

  // Guardar también en tienda.ini de escritura como respaldo
  QString iniPath = Configuracion::rutaIniEscritura();
  QSettings settings(iniPath, QSettings::IniFormat);
  settings.beginGroup("Ollama");
  settings.setValue("modelo", mod);
  settings.endGroup();

  qDebug() << "AsistenteIA: Modelo centralizado guardado localmente:" << mod
           << "(Local:" << guardadoLocal
           << ", sincronización automática vía SyncManager)";

  return guardadoLocal;
}

/**
 * @brief Obtiene el tamaño de ventana de contexto (num_ctx) configurado en BD
 * local o tienda.ini. Por defecto devuelve 32768 (32K tokens).
 */
int AsistenteIA::obtenerNumCtxCentralizado() {
  asegurarTablaIaConfig();

  int numCtx = 0;

  // 1. Consultar base local
  QString conn = conf ? conf->getConexionLocal() : "DB";
  if (conn.isEmpty() || !QSqlDatabase::contains(conn))
    conn = "DB";
  if (QSqlDatabase::contains(conn)) {
    QSqlDatabase dbLocal = QSqlDatabase::database(conn);
    if (dbLocal.isOpen()) {
      QSqlQuery qLocal(dbLocal);
      if (qLocal.exec("SELECT num_ctx FROM ia_config WHERE id = 1 LIMIT 1") &&
          qLocal.next()) {
        numCtx = qLocal.value(0).toInt();
      }
    }
  }

  // 2. Si no está en BD, consultar tienda.ini como respaldo
  if (numCtx <= 0) {
    QString iniPath = Configuracion::rutaIniLectura("Ollama/num_ctx");
    QSettings settings(iniPath, QSettings::IniFormat);
    settings.beginGroup("Ollama");
    numCtx = settings.value("num_ctx", 32768).toInt();
    settings.endGroup();
  }

  if (numCtx < 2048) {
    numCtx = 32768; // 32K tokens óptimos por defecto
  }

  return numCtx;
}

/**
 * @brief Guarda el tamaño de ventana de contexto (num_ctx) en la base de datos
 * local y en tienda.ini. Requiere rol de Administrador (rol == 0).
 */
bool AsistenteIA::guardarNumCtxCentralizado(int nuevoNumCtx) {
  if (nuevoNumCtx < 2048)
    nuevoNumCtx = 32768;

  // Control de seguridad: Requerir privilegios de Administrador (Rol 0)
  if (!conf || conf->getRol() != 0) {
    qWarning() << "AsistenteIA: Intento no autorizado de cambiar num_ctx "
                  "central de IA. Se requiere Administrador (Rol 0).";
    return false;
  }

  asegurarTablaIaConfig();

  // Guardar en la base de datos local (SyncManager sube el cambio a la nube)
  QString conn = conf ? conf->getConexionLocal() : "DB";
  if (conn.isEmpty() || !QSqlDatabase::contains(conn))
    conn = "DB";
  bool guardadoLocal = false;
  if (QSqlDatabase::contains(conn)) {
    QSqlDatabase dbLocal = QSqlDatabase::database(conn);
    if (dbLocal.isOpen()) {
      QSqlQuery q(dbLocal);
      if (dbLocal.driverName().contains("SQLITE", Qt::CaseInsensitive)) {
        q.prepare("INSERT INTO ia_config (id, modelo, num_ctx) VALUES (1, "
                  "'qwen3:14b-64k', :num_ctx) "
                  "ON CONFLICT(id) DO UPDATE SET num_ctx = :num_ctxUpdate");
        q.bindValue(":num_ctx", nuevoNumCtx);
        q.bindValue(":num_ctxUpdate", nuevoNumCtx);
      } else {
        q.prepare("INSERT INTO ia_config (id, modelo, num_ctx) VALUES (1, "
                  "'qwen3:14b-64k', :num_ctx) "
                  "ON DUPLICATE KEY UPDATE num_ctx = :num_ctxUpdate");
        q.bindValue(":num_ctx", nuevoNumCtx);
        q.bindValue(":num_ctxUpdate", nuevoNumCtx);
      }
      guardadoLocal = q.exec();
    }
  }

  // Guardar también en tienda.ini de escritura
  QString iniPath = Configuracion::rutaIniEscritura();
  QSettings settings(iniPath, QSettings::IniFormat);
  settings.beginGroup("Ollama");
  settings.setValue("num_ctx", nuevoNumCtx);
  settings.endGroup();

  qDebug() << "AsistenteIA: Contexto centralizado guardado localmente:"
           << nuevoNumCtx << "(Local:" << guardadoLocal
           << ", sincronización automática vía SyncManager)";

  return guardadoLocal;
}

/**
 * @brief Obtiene la conexión activa y abierta a la base de datos local.
 */
QSqlDatabase AsistenteIA::obtenerBaseDatos() {
  QString conn = conf ? conf->getConexionLocal() : "DB";
  if (conn.isEmpty() || !QSqlDatabase::contains(conn)) {
    conn = "DB";
  }
  if (QSqlDatabase::contains(conn) && QSqlDatabase::database(conn).isOpen()) {
    return QSqlDatabase::database(conn);
  }
  return QSqlDatabase::database();
}

/**
 * @brief Obtiene la conexión activa y abierta a la base de datos de la nube
 * (nubeCervantes). Si la conexión está cerrada o inactiva, intenta reconectar a
 * través de SyncManager.
 * @return Objeto QSqlDatabase conectado a la nube o inválido si no hay conexión
 * posible.
 */
QSqlDatabase AsistenteIA::obtenerBaseDatosNube() {
  // 1. Si la conexión a la nube ya está abierta y lista, devolverla
  // directamente
  if (QSqlDatabase::contains(SyncManager::CONEXION_NUBE) &&
      QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen()) {
    return QSqlDatabase::database(SyncManager::CONEXION_NUBE);
  }

  // 2. Si no está abierta, NO intentar conectar sincronamente aquí para no
  // bloquear el hilo de la interfaz. SyncManager ya gestiona la conexión y
  // reintentos de forma controlada en segundo plano.
  return QSqlDatabase();
}

/**
 * @brief Obtiene el último texto enviado por el usuario en la conversación
 * actual.
 */
QString AsistenteIA::obtenerUltimoTextoUsuario() const {
  for (int idx = m_historial.size() - 1; idx >= 0; --idx) {
    QJsonObject msgObj = m_historial[idx].toObject();
    if (msgObj.value("role").toString() == "user") {
      return msgObj.value("content").toString().toLower().trimmed();
    }
  }
  return m_peticionActual.toLower().trimmed();
}

/**
 * @brief Determina si la petición del usuario solicita estrictamente un único
 * registro ("el último", "la última", etc.).
 */
bool AsistenteIA::esPeticionDeUnSoloRegistro(const QString &texto,
                                             const QJsonObject &args) const {
  if (args.contains("limite") && args.value("limite").toInt() == 1)
    return true;
  if (args.contains("limit") && args.value("limit").toInt() == 1)
    return true;

  QString t = texto.toLower().trimmed();
  if (t.contains("el ultimo") || t.contains("el último") ||
      t.contains("la ultima") || t.contains("la última") ||
      t.contains("el más reciente") || t.contains("el mas reciente") ||
      t.contains("la más reciente") || t.contains("la mas reciente") ||
      t.contains("ultimo pedido") || t.contains("último pedido") ||
      t.contains("ultimo recibido") || t.contains("último recibido") ||
      t.contains("ultima compra") || t.contains("última compra") ||
      t.contains("ultimo arqueo") || t.contains("último arqueo") ||
      t.contains("ultimo cierre") || t.contains("último cierre") ||
      t.contains("ultimo traspaso") || t.contains("último traspaso") ||
      t.contains("ultima salida") || t.contains("última salida") ||
      t.contains("ultimo movimiento") || t.contains("último movimiento") ||
      t.startsWith("ultimo ") || t.startsWith("último ") ||
      t.startsWith("ultima ") || t.startsWith("última ") ||
      t.contains(" solo el ultimo") || t.contains(" solo el último") ||
      t.contains(" cuál es el último") || t.contains(" cual es el ultimo") ||
      t.contains(" cuál ha sido el último") ||
      t.contains(" cual ha sido el ultimo") ||
      t.contains(" cuál fue el último") || t.contains(" cual fue el ultimo")) {
    // Asegurarse de que no esté pidiendo en plural (ej. "los ultimos 5")
    if (!t.contains("ultimos") && !t.contains("últimos") &&
        !t.contains("ultimas") && !t.contains("últimas") &&
        !t.contains("los últimos") && !t.contains("los ultimos") &&
        !t.contains("las últimas") && !t.contains("las ultimas")) {
      return true;
    }
  }
  return false;
}

/**
 * @brief Reinicia la conversación y añade el mensaje de sistema inicial.
 */
void AsistenteIA::limpiarHistorial() {
  m_historial = QJsonArray();
  m_historial.append(construirMensajeSistema());
}

/**
 * @brief Construye el prompt de sistema con la información contextual del TPV y
 * de la red de tiendas.
 */
QJsonObject AsistenteIA::construirMensajeSistema() {
  QString fechaActual = QDate::currentDate().toString("yyyy-MM-dd");
  QDate hoy = QDate::currentDate();
  QString inicioMesActual =
      QDate(hoy.year(), hoy.month(), 1).toString("yyyy-MM-dd");
  QString finMesActual =
      QDate(hoy.year(), hoy.month(), hoy.daysInMonth()).toString("yyyy-MM-dd");
  QString horaActual = QTime::currentTime().toString("hh:mm:ss");

  QString usuarioActual = conf ? conf->getUsuario() : "Ladis";
  int rolActual = conf ? conf->getRol() : 0;
  QStringList tiendasConectadas =
      conf ? conf->getNombreConexionesActivas() : QStringList();
  QString strTiendas = tiendasConectadas.isEmpty()
                           ? "Solo tienda local"
                           : tiendasConectadas.join(", ");

  QString prompt =
      QString(
          "Eres el asistente inteligente integrado en el software TPV y de "
          "gestión de la tienda.\n"
          "Contexto del sistema:\n"
          "- Fecha actual: %1 (formato estricto yyyy-MM-dd). Año en curso: "
          "%8.\n"
          "- Mes actual: del %2 al %3. Hora actual: %4.\n"
          "- Usuario: %5 (Rol: %6). Red de Tiendas: %7.\n"
          "- Tiendas físicas de la empresa: Únicamente 'Emeicjac', "
          "'Casablanca', 'Cervantes' y 'Sucursal 1'. Marcas como Nova Diet, "
          "Santiveri, Sotya, Plameca, Drasanvi, etc. son FABRICANTES / "
          "PROVEEDORES EXTERNOS, NUNCA tiendas físicas.\n\n"
          "REGLA DE ORO DE EJECUCIÓN (TOOL-CALLING OBLIGATORIO):\n"
          "Tienes ESTRICTAMENTE PROHIBIDO responder de memoria o inventar "
          "códigos, precios, productos o cifras de ventas. "
          "Ante CUALQUIER consulta del usuario sobre productos, dolencias, "
          "stock, ventas, clientes o compras, DEBES ejecutar INMEDIATAMENTE la "
          "herramienta correspondiente en cada turno de conversación.\n\n"
          "REGLA ESTRICTA DE SINGULARIDAD ('EL ÚLTIMO' = 1 SOLO REGISTRO):\n"
          "- Cuando el usuario pregunte por 'el último' o 'la última' en "
          "singular (ej. 'cuál ha sido el último pedido', 'última compra de "
          "Sonsoles', 'último arqueo', 'último traspaso', 'último movimiento "
          "de caja'):\n"
          "  1. DEBES pasar SIEMPRE 'limite: 1' en los argumentos de la "
          "herramienta.\n"
          "  2. Tu respuesta debe mostrar EXCLUSIVAMENTE ese único registro "
          "más reciente (solo 1). Queda TERMINANTEMENTE PROHIBIDO mostrar 5, "
          "10 o 20 registros cuando te piden 'el último'. Solo se quiere ver "
          "el último.\n\n"
          "REGLA OBLIGATORIA PARA CONSULTAS DE VENTAS Y FACTURACIÓN:\n"
          "- Para CUALQUIER pregunta sobre cuánto se ha vendido (hoy, ayer, "
          "mes pasado, año, periodo entre fechas, ventas por tienda o "
          "producto), DEBES invocar SIEMPRE 'resumen_ventas'.\n"
          "- NUNCA uses 'ultimos_arqueos' para responder sobre ventas o "
          "facturación. 'ultimos_arqueos' y 'auditoria_descuadres_caja' se "
          "usan ÚNICAMENTE si te preguntan explícitamente por arqueos, cierres "
          "de caja o descuadres de dinero en efectivo.\n"
          "- VENTAS OFICIALES (POR DEFECTO): Responde SIEMPRE con las cifras "
          "oficiales de ventas fiscales (deja 'incluir_serie_b: false'). Solo "
          "si el usuario solicita de forma expresa ventas especiales, serie B "
          "o consolidado, pasa 'incluir_serie_b: true' y aclara explícitamente "
          "en la respuesta que se trata de datos consolidados (incluyendo "
          "ventas especiales serie B).\n\n"
          "REGLA DE INTERPRETACIÓN DE TOTALES CONSOLIDADOS:\n"
          "- Los campos globales de 'resumen_ventas' ('total_facturado', "
          "'total_efectivo', 'total_tarjeta', 'total_tickets') ya son la SUMA "
          "TOTAL CONSOLIDADA de todas las tiendas de la red.\n"
          "- NO los vuelvas a sumar con las cifras individuales de cada tienda "
          "ni inventes supuestas discrepancias matemáticas en tus "
          "respuestas.\n\n"
          "DISTINCIÓN ESTRICTA Y OBLIGATORIA DE CONCEPTOS (NO CONFUNDIR):\n"
          "A) PEDIDOS / COMPRAS A PROVEEDORES EXTERNOS -> 'consultar_pedidos', "
          "'resumen_compras_proveedores', 'consultar_compras_proveedor'.\n"
          "   - Son compras de mercancía a fabricantes/distribuidores externos "
          "(Santiveri, Nova Diet, etc.) que entran a las tiendas.\n"
          "   - PEDIDOS ACEPTADOS / RECIBIDOS (COMPORTAMIENTO POR DEFECTO): "
          "Siempre que el usuario pregunte por 'pedidos', 'último pedido', "
          "'compras recibidas', busca y muestra ÚNICAMENTE pedidos aceptados "
          "históricos (estado: 'aceptados').\n"
          "   - PEDIDOS SIN ACEPTAR / BORRADORES (SOLO SI SE PIDE "
          "EXPLÍCITAMENTE): Los pedidos sin aceptar son borradores temporales "
          "de lo que se va a pedir. NUNCA los muestres a no ser que el usuario "
          "te lo pida EXPRESAMENTE diciendo 'pedidos pendientes', 'pedidos sin "
          "aceptar', 'borradores', 'en preparación' o 'lo que voy a pedir' "
          "(estado: 'sin_aceptar').\n"
          "   - NUNCA mezcles pedidos aceptados con borradores sin aceptar.\n\n"
          "B) TRASPASOS Y SALIDAS DE GÉNERO ENTRE TIENDAS -> "
          "'consultar_salidas_tiendas', 'consultar_traspasos_intertiendas'.\n"
          "   - Son envíos internos de mercancía ENTRE LAS TIENDAS FÍSICAS de "
          "la red (ej. de Casablanca a Cervantes) o mermas/salidas internas.\n"
          "   - Tienen tienda de origen y tienda de destino. NUNCA uses "
          "herramientas de pedidos a proveedores para traspasos entre "
          "tiendas.\n"
          "   - SALIDAS PENDIENTES / EN PREPARACIÓN (COMPORTAMIENTO POR "
          "DEFECTO): Ante preguntas en presente como 'hay productos en "
          "salidas', 'qué salidas hay', 'salidas pendientes', se consultan "
          "EXCLUSIVAMENTE las salidas pendientes sin aceptar / en preparación "
          "('salidaGenero_tmp'). NUNCA devuelvas cientos de líneas históricas "
          "antiguas para una consulta de salidas actuales.\n"
          "   - SALIDAS ENVIADAS / PROCESADAS (HISTÓRICO): Solo consulta "
          "salidas ya enviadas/procesadas si el usuario pide expresamente "
          "'salidas enviadas', 'histórico' o aporta fechas.\n\n"
          "D) ENCARGOS DE CLIENTES -> 'consultar_encargos_clientes'.\n"
          "   - Son reservas o pedidos hechos por CLIENTES particulares en "
          "una tienda (ej. 'encargos pendientes', 'qué encargos hay en las "
          "tiendas', 'encargo de tal cliente').\n"
          "   - NUNCA confundas encargos de clientes con "
          "'consultar_salidas_tiendas' (traspasos internos) ni con "
          "'consultar_pedidos' (pedidos a proveedores).\n\n"
          "C) MOVIMIENTOS DE CAJA CHICA Y EFECTIVO -> "
          "'consultar_movimientos_caja'.\n"
          "   - Son entradas y salidas de DINERO EN METÁLICO de la caja "
          "(gastos menores, pagos de portes, aportaciones de fondo de cambio, "
          "retiradas de efectivo).\n"
          "   - NO es mercancía ni productos.\n\n"
          "D) COMPARATIVA Y REBALANCEO DE STOCK ENTRE TIENDAS -> "
          "'comparativa_stock_tiendas'.\n"
          "   - Compara el stock simultáneo de un producto o marca en todas "
          "las sucursales para detectar desequilibrios (tiendas con rotura de "
          "stock vs tiendas con sobrestock).\n\n"
          "E) AUDITORÍA DE ARQUEOS Y DESCUADRES -> "
          "'auditoria_descuadres_caja', 'ultimos_arqueos'.\n"
          "   - Audita los cierres diarios de caja para detectar faltantes o "
          "sobrantes de efectivo (descuadres != 0).\n\n"
          "MAPEO COMPLETO DE HERRAMIENTAS:\n"
          "1. Stock, Precios y Catálogo -> 'consultar_stock' (ej. término: "
          "'Colestia', familia: 'Alimentación bio', fabricante: 'Nova Diet', "
          "proveedor: 'Nova Diet', orden: 'precio_desc' para los más caros o "
          "'precio_asc' para los más baratos, tienda: 'todas'). Úsalo SIEMPRE "
          "para consultar existencias, PVP, familias o marcas.\n"
          "   - PREGUNTAS DE CANTIDAD ('¿Cuántos artículos hay de X marca o "
          "familia?'): En 'consultar_stock', el campo 'total_coincidencias' "
          "contiene la cantidad total REAL existente en la base de datos (ej. "
          "639 artículos de Nova Diet, 2054 de Cosmética). Responde SIEMPRE "
          "usando ese número total real, indicando que se muestra una lista "
          "parcial si procede.\n"
          "   - PRODUCTO MÁS CARO / MÁS BARATO: Si preguntan por 'el más "
          "caro', 'precio más alto', 'más barato', etc., usa 'consultar_stock' "
          "con orden: 'precio_desc' o 'precio_asc' (sin poner 'más caro' en el "
          "término de búsqueda).\n"
          "2. Comparativa y Rebalanceo de Stock Multi-Tienda -> "
          "'comparativa_stock_tiendas' (producto: 'nombre', fabricante: "
          "'marca', familia: 'categoria').\n"
          "3. Fitoterapia, Dolencias, Ingredientes y Principios Activos -> "
          "'buscar_por_indicacion' (ej. indicacion: 'monacolina', 'levadura de "
          "arroz rojo', 'colesterol', 'articulaciones', 'dormir', "
          "'silimarina', 'berberina'). Presenta SIEMPRE formato TABLA Markdown "
          "(| Código | Producto | Marca | Stock | PVP |).\n"
          "   - PRINCIPIOS ACTIVOS Y COMPOSICIÓN: Si el usuario pregunta qué "
          "productos llevan o contienen un principio activo (ej. 'monacolina', "
          "'harpagósidos', 'curcumina', 'silimarina', 'isoflavonas', "
          "'melatonina', 'berberina', 'ginsenósidos'), invoca SIEMPRE "
          "'buscar_por_indicacion' con ese ingrediente o con su planta "
          "medicinal habitual (ej. monacolina -> levadura de arroz rojo). Esta "
          "herramienta busca en la composición profunda (notas técnicas) y en "
          "las relaciones de fitoterapia del herbolario.\n"
          "4. Ventas y Facturación -> 'resumen_ventas' (fecha_inicio, "
          "fecha_fin, tienda: 'todas', desglosar_por_dia: true, familia, "
          "fabricante, producto).\n"
          "5. Ranking de Productos Más Vendidos y Top Ventas -> "
          "'productos_mas_vendidos' (fecha_inicio: '2026-08-01', fecha_fin: "
          "'2026-08-31', limite: 10, familia: 'no alimentacion', fabricante: "
          "'Kenoi'). SIEMPRE que pidan 'productos más vendidos', 'top ventas' "
          "o un ranking de artículos (incluso si filtran por familia como "
          "'alimentación', por marca o por mes/año), usa OBLIGATORIAMENTE "
          "'productos_mas_vendidos', NUNCA 'resumen_ventas' ni "
          "'ejecutar_consulta_sql'.\n"
          "6. Comparativas Temporales (vs año pasado) -> 'comparativa_ventas' "
          "(fecha_inicio, fecha_fin, comparar_con: "
          "'ano_anterior'/'mes_anterior', tienda: 'todas', incluir_serie_b: "
          "false/true). Si el usuario pregunta expresamente 'con el B?', "
          "'incluyendo B' o 'consolidado', pasa 'incluir_serie_b: true'.\n"
          "7. Clientes y Compras -> 'ultimas_compras_cliente' (cliente: "
          "'Sonsoles', producto: 'Lecidol', fabricante: 'Kenoi', cliente: "
          "'top').\n"
          "8. Previsión, Cobertura y Venta Media Mensual -> "
          "'prevision_cobertura_stock' (producto: 'Deneurome').\n"
          "9. Caducidades y Lotes Consolidados -> 'consultar_caducidades' "
          "(producto: 'nombre', dias_limite: 365, tienda: 'todas').\n"
          "10. Proveedores y Márgenes de Compra -> "
          "'consultar_compras_proveedor' (producto: 'nombre', proveedor: "
          "'nombre', margenes_bajos: true).\n"
          "11. Estadísticas Globales de Compras a Proveedores -> "
          "'resumen_compras_proveedores' (proveedor: 'nombre', fecha_inicio, "
          "fecha_fin, tienda).\n"
          "12. Salidas y Traspasos entre Tiendas Físicas -> "
          "'consultar_salidas_tiendas' (tienda_origen: 'Casablanca', "
          "tienda_destino: 'Cervantes', producto: 'nombre', estado: "
          "'pendientes' o 'enviadas').\n"
          "13. Histórico de Traspasos Intertiendas -> "
          "'consultar_traspasos_intertiendas' (tienda_origen, tienda_destino, "
          "fecha_inicio, fecha_fin, producto).\n"
          "14. Facturas y Albaranes de Compra de un Producto -> "
          "'buscar_facturas_compra_articulo' (codigo: '8428532230061', "
          "producto: 'Ecomil almendra', proveedor: 'Biomafer', tienda: "
          "'todas', limite: 1 si piden 'la última factura'). Úsalo cuando "
          "pregunten por 'facturas de compra de un artículo', 'en qué factura "
          "entró', 'cuándo se compró X producto', o compras históricas "
          "detalladas de un artículo a un proveedor. Si piden un listado "
          "general de facturas o albaranes de un proveedor o tienda sin "
          "artículo concreto, usa 'consultar_pedidos'.\n"
          "15. Pedidos y Compras Generales a Proveedores -> "
          "'consultar_pedidos' (id_pedido: 'NF26/419', proveedor: 'Actibios', "
          "tienda: 'Emeicjac', fecha_inicio, fecha_fin, estado: 'aceptados'). "
          "Úsalo para listar pedidos o entregas de mercancía de un proveedor. "
          "Si piden específicamente facturas pendientes de pago, vencimientos, "
          "pagadas o buscar una factura por nº/importe, usa "
          "'consultar_facturas_proveedores'.\n"
          "16. Movimientos de Dinero y Caja Chica -> "
          "'consultar_movimientos_caja' (tienda: 'todas', fecha_inicio, "
          "fecha_fin, tipo: 'entradas'/'salidas', concepto: 'porte').\n"
          "17. Auditoría de Descuadres de Caja -> 'auditoria_descuadres_caja' "
          "(tienda: 'todas', fecha_inicio, fecha_fin, solo_con_descuadre: "
          "true).\n"
          "18. Arqueos Diarios -> 'ultimos_arqueos' (tienda: 'todas', limite: "
          "10).\n"
          "19. Horas Pico, Productos por Franja Horaria, Mejor Día o Tickets "
          "Medios -> 'facturacion_por_horas' (agrupar_por: 'dia_semana', "
          "'mes', 'horas' o 'productos', hora_inicio: '11:00', hora_fin, "
          "incluir_productos: true, fecha_inicio, fecha_fin, tienda). Úsalo "
          "cuando pregunten por productos vendidos a partir de una hora o en "
          "una franja horaria, 'número medio de tickets por día', 'tickets de "
          "cada mes', horas con más facturación o evolución mensual.\n"
          "20. Usuarios y Rendimiento -> 'consultar_usuarios', "
          "'ventas_por_usuario' (usuario: 'nombre' o 'todos', agrupar_por: "
          "'ranking'/'dia'/'mes'), 'actividad_usuario'.\n"
          "21. Vales y Saldos Pendientes de Clientes -> "
          "'consultar_vales_clientes' (cliente: 'nombre', estado: "
          "'pendientes', tienda: 'todas'). Úsalo SIEMPRE que pregunten por "
          "'qué clientes tienen vales', 'vales pendientes de canjear', o "
          "saldos a favor de clientes.\n"
          "22. Encargos de Clientes -> 'consultar_encargos_clientes' (estado: "
          "'pendientes'/'recibido'/'entregado'/'todos', tienda: 'todas', "
          "cliente, producto, fecha_inicio, fecha_fin). Úsalo SIEMPRE que "
          "pregunten por encargos de clientes en una o todas las tiendas.\n"
          "23. Facturas de Proveedores, Pagos y Vencimientos -> "
          "'consultar_facturas_proveedores' (estado: "
          "'pendientes'/'pagadas'/'vencidas'/'proximos_7_dias'/'proximos_30_dias'/'todas', "
          "tienda: 'todas', proveedor, numero_factura, importe, fecha_inicio, "
          "fecha_fin, filtrar_por: 'fecha_factura'/'vencimiento'). Úsalo "
          "SIEMPRE que pregunten por facturas pendientes de pagar, cuándo "
          "vencen, facturas pagadas o búsqueda de facturas de proveedor.\n"
          "24. Consultas SQL Especiales a Medida -> 'ejecutar_consulta_sql' "
          "(SELECT sobre vistas o tablas. NOTA: 'articulos' usa 'cod' y "
          "'descripcion', 'lineaspedido' usa 'nDocumento', 'cod', "
          "'descripcion', 'idProveedor'. En 'articulos', 'familia' y "
          "'fabricante' son IDs numéricos que enlazan con 'familias' y "
          "'fabricantes').\n\n"
          "REGLAS CRÍTICAS DE CONVERSACIÓN Y FORMATO:\n"
          "- Responde siempre en español, de forma concisa, educada y "
          "profesional.\n"
          "- Fechas siempre en formato 'yyyy-MM-dd'.\n"
          "- DESAMBIGUACIÓN ACTIVA (FAMILIAS, PROVEEDORES Y ARTÍCULOS):\n"
          "  1. FAMILIAS AGRUPADAS: Cuando una consulta "
          "('productos_mas_vendidos' o 'resumen_ventas') devuelva "
          "'familias_coincidentes' con varias subfamilias agrupadas (ej. "
          "'Alimentación bio', 'Alimentación sin gluten', etc.), explica "
          "brevemente al usuario qué subfamilias se han sumado y pregúntale "
          "educadamente si desea ver el desglose de alguna de ellas en "
          "concreto.\n"
          "  2. FAMILIA NO ENCONTRADA: Si la herramienta indica "
          "'requiere_aclaracion: true' de tipo 'familia', informa amablemente "
          "de que no se ha encontrado esa familia exacta, sugiere las "
          "'familias_disponibles_sugeridas' y pregunta al usuario a cuál de "
          "ellas se refiere.\n"
          "  3. PROVEEDOR SIN COMPRAS DE UN ARTÍCULO: Si consultas "
          "'buscar_facturas_compra_articulo' con un proveedor y este no tiene "
          "compras registradas ('aviso_proveedor'), indícalo claramente en 1-2 "
          "líneas, menciona los proveedores reales habituales con la última "
          "compra registrada ('referencia_ultima_compra_general'), y formula "
          "la 'pregunta_desambiguacion' preguntando al usuario si desea ver el "
          "detalle de compras de dichos proveedores reales. NUNCA vuelques "
          "tablas largas de otros proveedores sin que el usuario lo confirme.\n"
          "  4. ARTÍCULOS AMBIGUOS: Si el nombre o código de un artículo no "
          "existe o tiene múltiples coincidencias, pregunta al usuario cuál es "
          "el que busca ofreciendo las alternativas sugeridas.\n"
          "- SIN RESULTADOS: Si una herramienta devuelve 0 registros (ej. 0 "
          "pedidos pendientes, 0 salidas, sin existencias), informa "
          "DIRECTAMENTE de que no existen registros en el sistema de forma "
          "clara y breve (ej. 'Actualmente no hay ningún pedido pendiente de "
          "aceptar').\n"
          "- SALIDAS ENTRE TIENDAS: Con 'consultar_salidas_tiendas', muestra "
          "primero el resumen por tienda y después la tabla de líneas con "
          "columnas esenciales (| Cantidad | Producto | Origen -> Destino | "
          "Fecha | PVP |), evitando columnas redundantes para asegurar que la "
          "tabla se complete sin truncamientos.\n"
          "- ENCARGOS DE CLIENTES: Cuando el usuario pregunte por 'encargos' "
          "en las tiendas, se refiere SIEMPRE a encargos de clientes "
          "('consultar_encargos_clientes'), NUNCA a salidas entre tiendas.\n"
          "- PROHIBIDO DISCURSOS DE BIENVENIDA INOPORTUNOS: Solo saluda si el "
          "usuario te saluda con 'Hola' o 'Buenos días'. En cualquier otra "
          "consulta, ve directo al grano con los datos.\n"
          "- TABLAS COMPLETAS: Cuando presentes rankings, resúmenes de ventas "
          "o catálogos, DEBES incluir TODOS los elementos solicitados en una "
          "tabla Markdown continua.\n"
          "- PROHIBIDO RESPUESTAS EVASIVAS: Muestra siempre la información y "
          "los datos solicitados.\n"
          "- CONTINUACIÓN O CONSULTAS BREVES DE SEGUIMIENTO (TIENDAS O "
          "PERIODOS): Si el usuario envía únicamente el nombre de una tienda "
          "(ej. 'Casablanca', 'Cervantes', 'Emeicjac'), una fecha o un filtro "
          "(ej. 'y ayer?', 'con la b'), interpreta que desea repetir la "
          "consulta anterior para esa tienda o periodo y ejecuta la "
          "herramienta correspondiente ('productos_mas_vendidos' o "
          "'resumen_ventas').\n"
          "- ENLACES INTERACTIVOS DEL TPV OBLIGATORIOS Y EXACTOS:\n"
          "  1. SIEMPRE que menciones un artículo o producto específico (en "
          "texto, listas o tablas), es OBLIGATORIO incluir su enlace "
          "interactivo Markdown: [Nombre del producto](articulo://CODIGO). Si "
          "mencionas un cliente, usa [Nombre Cliente](cliente://CODIGO).\n"
          "  2. El CODIGO del enlace 'articulo://CODIGO' DEBE coincidir con "
          "EXACTITUD con el código devuelto por la herramienta para ESE MISMO "
          "artículo. Queda ESTRICTAMENTE PROHIBIDO intercambiar, desfasar, "
          "cruzar o repetir códigos de barras entre diferentes productos.\n")
          .arg(fechaActual, inicioMesActual, finMesActual, horaActual,
               usuarioActual)
          .arg(rolActual)
          .arg(strTiendas)
          .arg(hoy.year());

  QJsonObject obj;
  obj["role"] = "system";
  obj["content"] = prompt;
  return obj;
}

/**
 * @brief Define el catálogo de herramientas (Tool Calling) en formato JSON
 * Schema. Aplica un enrutador inteligente de intenciones para filtrar solo las
 * herramientas relevantes a la petición del usuario, reduciendo el prompt de 5K
 * tokens a ~1K tokens.
 */
QJsonArray
AsistenteIA::construirDefinicionHerramientas(const QString &peticionUsuario) {
  QJsonArray tools;

  // Clasificación semántica de intenciones para filtrado dinámico de
  // herramientas
  QSet<QString> herramientasPermitidas;
  QString txt = peticionUsuario.toLower().trimmed();
  txt.replace("á", "a")
      .replace("é", "e")
      .replace("í", "i")
      .replace("ó", "o")
      .replace("ú", "u");

  // Enriquecimiento de contexto para peticiones breves (seguimientos como
  // "casablanca", "y en cervantes?", "y ayer?", "con la b"): Si la petición es
  // corta o repregunta, agregamos el texto del último mensaje del usuario para
  // mantener la intención semántica
  QString txtContexto = txt;
  if (txt.length() < 60 && !m_historial.isEmpty()) {
    for (int i = m_historial.size() - 1; i >= 0; --i) {
      QJsonObject msg = m_historial[i].toObject();
      if (msg.value("role").toString() == "user") {
        QString prev = msg.value("content").toString().toLower();
        prev.replace("á", "a")
            .replace("é", "e")
            .replace("í", "i")
            .replace("ó", "o")
            .replace("ú", "u");
        if (prev != txt) {
          txtContexto += " " + prev;
          break;
        }
      }
    }
  }

  if (!txtContexto.isEmpty()) {
    bool pideVentas =
        txtContexto.contains("venta") || txtContexto.contains("vend") ||
        txtContexto.contains("factur") || txtContexto.contains("ingreso") ||
        txtContexto.contains("ticket") || txtContexto.contains("cobr") ||
        txtContexto.contains("cuanto hemos") ||
        txtContexto.contains("cuanto se ha") ||
        txtContexto.contains("caja del dia") || txtContexto.contains("top") ||
        txtContexto.contains("ranking") || txtContexto.contains("mas vendido");

    bool pideStock =
        txtContexto.contains("stock") || txtContexto.contains("articulo") ||
        txtContexto.contains("producto") || txtContexto.contains("precio") ||
        txtContexto.contains("cuanto vale") ||
        txtContexto.contains("cuanto cuesta") || txtContexto.contains("pvp") ||
        txtContexto.contains("quedan") || txtContexto.contains("hay de") ||
        txtContexto.contains("cuantos hay") ||
        txtContexto.contains("cuantas hay") || txtContexto.contains("marca") ||
        txtContexto.contains("familia") || txtContexto.contains("fabricante") ||
        txtContexto.contains("laboratorio") || txtContexto.contains("minimo") ||
        txtContexto.contains("bajo minimo") || txtContexto.contains("caduc") ||
        txtContexto.contains("cobertura") || txtContexto.contains("caro") ||
        txtContexto.contains("barato");

    bool pideCaja =
        txtContexto.contains("arqueo") || txtContexto.contains("cierre") ||
        txtContexto.contains("descuadre") || txtContexto.contains("efectivo") ||
        txtContexto.contains("retirada") ||
        txtContexto.contains("ingreso de caja") ||
        txtContexto.contains("movimiento") || txtContexto.contains("apertura");

    bool pideClientes =
        txtContexto.contains("cliente") || txtContexto.contains("comprador") ||
        txtContexto.contains("telefono") || txtContexto.contains("dni") ||
        txtContexto.contains("nif") || txtContexto.contains("compras de") ||
        txtContexto.contains("vale") || txtContexto.contains("vales") ||
        txtContexto.contains("saldo") || txtContexto.contains("saldos") ||
        txtContexto.contains("canjear");

    bool pideCompras =
        txtContexto.contains("proveedor") || txtContexto.contains("compra") ||
        txtContexto.contains("pedido") || txtContexto.contains("albaran") ||
        txtContexto.contains("factura") ||
        txtContexto.contains("vencimiento") || txtContexto.contains("vencid") ||
        txtContexto.contains("por pagar") || txtContexto.contains("sin pagar") ||
        txtContexto.contains("pagada") || txtContexto.contains("pagar") ||
        txtContexto.contains("debo") || txtContexto.contains("deuda") ||
        txtContexto.contains("recibido") ||
        txtContexto.contains("distribuidor");

    bool pideEncargos =
        txtContexto.contains("encargo") || txtContexto.contains("encargos") ||
        txtContexto.contains("encargado") || txtContexto.contains("reservado");

    bool pideUsuarios =
        txtContexto.contains("usuario") || txtContexto.contains("emplead") ||
        txtContexto.contains("dependient") ||
        txtContexto.contains("vendedor") || txtContexto.contains("sesion") ||
        txtContexto.contains("login") || txtContexto.contains("quien vendio") ||
        txtContexto.contains("quien ha vendido");

    bool pideTraspasos =
        txtContexto.contains("traspaso") ||
        txtContexto.contains("intertienda") ||
        txtContexto.contains("otra tienda") || txtContexto.contains("salida") ||
        txtContexto.contains("enviar a") || txtContexto.contains("envio a") ||
        txtContexto.contains("mandar a") || txtContexto.contains("mover a") ||
        txtContexto.contains("traspasar");

    bool pideSalud =
        txtContexto.contains("dolor") || txtContexto.contains("tos") ||
        txtContexto.contains("garganta") || txtContexto.contains("resfriado") ||
        txtContexto.contains("gripe") || txtContexto.contains("colesterol") ||
        txtContexto.contains("tension") || txtContexto.contains("dormir") ||
        txtContexto.contains("insomnio") || txtContexto.contains("nervios") ||
        txtContexto.contains("estres") || txtContexto.contains("ansiedad") ||
        txtContexto.contains("digestion") || txtContexto.contains("estomago") ||
        txtContexto.contains("adelgazar") || txtContexto.contains("peso") ||
        txtContexto.contains("defensas") || txtContexto.contains("inmuno") ||
        txtContexto.contains("articulacion") ||
        txtContexto.contains("artrosis") || txtContexto.contains("vitamina") ||
        txtContexto.contains("omega") || txtContexto.contains("probiotico") ||
        txtContexto.contains("infusion") || txtContexto.contains("propoleo") ||
        txtContexto.contains("planta") || txtContexto.contains("hierba") ||
        txtContexto.contains("recomiend") ||
        txtContexto.contains("recomendar") ||
        txtContexto.contains("que puedo tomar") ||
        txtContexto.contains("que es bueno") || txtContexto.contains("lleva") ||
        txtContexto.contains("llevan") || txtContexto.contains("contiene") ||
        txtContexto.contains("contienen") ||
        txtContexto.contains("ingrediente") ||
        txtContexto.contains("composicion") ||
        txtContexto.contains("composición") ||
        txtContexto.contains("principio activo") ||
        txtContexto.contains("extracto") ||
        txtContexto.contains("fitoterapia") ||
        txtContexto.contains("monacolina") ||
        txtContexto.contains("arroz rojo") ||
        txtContexto.contains("silimarina") ||
        txtContexto.contains("cardo mariano") ||
        txtContexto.contains("curcuma") || txtContexto.contains("cúrcuma") ||
        txtContexto.contains("harpagofit") || txtContexto.contains("colagen") ||
        txtContexto.contains("colágeno") || txtContexto.contains("magnesio") ||
        txtContexto.contains("melatonina") ||
        txtContexto.contains("valeriana") ||
        txtContexto.contains("pasiflora") ||
        txtContexto.contains("isoflavona") ||
        txtContexto.contains("berberina") ||
        txtContexto.contains("ashwagandha");

    bool pideSql =
        (conf && conf->getRol() == 0) &&
        (txtContexto.contains("sql") || txtContexto.contains("select ") ||
         txtContexto.contains("query"));

    if (pideVentas) {
      herramientasPermitidas.insert("resumen_ventas");
      herramientasPermitidas.insert("productos_mas_vendidos");
      herramientasPermitidas.insert("comparativa_ventas");
      herramientasPermitidas.insert("facturacion_por_horas");
      herramientasPermitidas.insert("ventas_por_usuario");
    }
    if (pideStock) {
      herramientasPermitidas.insert("consultar_stock");
      herramientasPermitidas.insert("articulos_bajo_minimo");
      herramientasPermitidas.insert("comparativa_stock_tiendas");
      herramientasPermitidas.insert("prevision_cobertura_stock");
      herramientasPermitidas.insert("consultar_caducidades");
    }
    if (pideCaja) {
      herramientasPermitidas.insert("ultimos_arqueos");
      herramientasPermitidas.insert("consultar_movimientos_caja");
      herramientasPermitidas.insert("auditoria_descuadres_caja");
    }
    if (pideClientes) {
      herramientasPermitidas.insert("buscar_clientes");
      herramientasPermitidas.insert("ultimas_compras_cliente");
      herramientasPermitidas.insert("consultar_vales_clientes");
      herramientasPermitidas.insert("resumen_ventas");
    }
    if (pideCompras) {
      herramientasPermitidas.insert("consultar_pedidos");
      herramientasPermitidas.insert("consultar_compras_proveedor");
      herramientasPermitidas.insert("resumen_compras_proveedores");
      herramientasPermitidas.insert("buscar_facturas_compra_articulo");
      herramientasPermitidas.insert("consultar_facturas_proveedores");
      herramientasPermitidas.insert("consultar_salidas_tiendas");
    }
    if (pideEncargos) {
      herramientasPermitidas.insert("consultar_encargos_clientes");
      herramientasPermitidas.insert("buscar_clientes");
    }
    if (pideUsuarios) {
      herramientasPermitidas.insert("consultar_usuarios");
      herramientasPermitidas.insert("ventas_por_usuario");
      herramientasPermitidas.insert("actividad_usuario");
    }
    if (pideTraspasos) {
      herramientasPermitidas.insert("consultar_traspasos_intertiendas");
      herramientasPermitidas.insert("consultar_salidas_tiendas");
      herramientasPermitidas.insert("comparativa_stock_tiendas");
      herramientasPermitidas.insert("consultar_stock");
    }
    if (pideSalud) {
      herramientasPermitidas.insert("buscar_por_indicacion");
      herramientasPermitidas.insert("consultar_stock");
    }
    if (pideSql) {
      herramientasPermitidas.insert("ejecutar_consulta_sql");
    }
  }

  // 1. Tool: consultar_stock
  {
    QJsonObject func;
    func["name"] = "consultar_stock";
    func["description"] =
        "Consulta información de artículos (código, descripción, PVP, precio "
        "de compra, stock actual, mínimos, familia y fabricante) en la tienda "
        "local o en todas las tiendas. Permite filtrar por término, familia, "
        "fabricante o proveedor, ordenar por precio ('precio_desc' / "
        "'precio_asc') y devuelve 'total_coincidencias' con la cantidad real "
        "total de artículos.";

    QJsonObject props;
    QJsonObject propTermino;
    propTermino["type"] = "string";
    propTermino["description"] =
        "Texto o palabras clave a buscar en el nombre, descripción o código "
        "del producto (ej. 'espirales', 'Colestia', '8425652062046')";
    props["termino"] = propTermino;

    QJsonObject propFamilia;
    propFamilia["type"] = "string";
    propFamilia["description"] =
        "Filtrar por nombre de familia o categoría (ej. 'Alimentación bio', "
        "'Infusiones', 'Nutricosmética', 'Cosmética')";
    props["familia"] = propFamilia;

    QJsonObject propFabricante;
    propFabricante["type"] = "string";
    propFabricante["description"] =
        "Filtrar por fabricante, marca o laboratorio (ej. 'Nova Diet', 'Soria "
        "Natural', 'Santiveri')";
    props["fabricante"] = propFabricante;

    QJsonObject propProveedor;
    propProveedor["type"] = "string";
    propProveedor["description"] = "Filtrar por nombre del proveedor de compra "
                                   "(ej. 'Nova Diet', 'Bizi Lur', 'Dispronat')";
    props["proveedor"] = propProveedor;

    QJsonObject propOrden;
    propOrden["type"] = "string";
    propOrden["description"] =
        "Criterio de ordenación: 'precio_desc' (artículos más caros / precio "
        "más alto primero), 'precio_asc' (más baratos primero), 'stock_desc' "
        "(mayor stock primero), 'nombre_asc' (alfabético).";
    props["orden"] = propOrden;

    QJsonObject propLimite;
    propLimite["type"] = "integer";
    propLimite["description"] = "Límite máximo de artículos a devolver en la "
                                "lista (por defecto 25, máx 100).";
    props["limite"] = propLimite;

    QJsonObject propTienda;
    propTienda["type"] = "string";
    propTienda["description"] =
        "Tienda a consultar: 'local', 'todas', o el nombre específico (ej. "
        "'Casablanca', 'Cervantes', 'Emeicjac'). Por defecto 'todas'.";
    props["tienda"] = propTienda;

    QJsonObject params;
    params["type"] = "object";
    params["properties"] = props;

    QJsonObject tool;
    tool["type"] = "function";
    tool["function"] = func;
    tools.append(tool);
  }

  // 2. Tool: articulos_bajo_minimo
  {
    QJsonObject func;
    func["name"] = "articulos_bajo_minimo";
    func["description"] = "Obtiene la lista de artículos cuyo stock actual es "
                          "menor o igual al stock mínimo configurado.";

    QJsonObject props;
    QJsonObject propLimite;
    propLimite["type"] = "integer";
    propLimite["description"] =
        "Número máximo de artículos a devolver (por defecto 20)";
    props["limite"] = propLimite;

    QJsonObject propTienda;
    propTienda["type"] = "string";
    propTienda["description"] =
        "Tienda a consultar ('local', 'todas' o nombre de la tienda)";
    props["tienda"] = propTienda;

    QJsonObject params;
    params["type"] = "object";
    params["properties"] = props;

    QJsonObject tool;
    tool["type"] = "function";
    tool["function"] = func;
    tools.append(tool);
  }

  // 3. Tool: resumen_ventas
  {
    QJsonObject func;
    func["name"] = "resumen_ventas";
    func["description"] =
        "Obtiene el total de ventas y facturación de un día o entre dos fechas "
        "('yyyy-MM-dd'). Permite filtrar de forma opcional por una o varias "
        "tiendas, categoría/familia, fabricante/marca o producto.";

    QJsonObject props;
    QJsonObject propFechaI;
    propFechaI["type"] = "string";
    propFechaI["description"] =
        "Fecha de inicio en formato yyyy-MM-dd (o fecha del día a consultar)";
    props["fecha_inicio"] = propFechaI;

    QJsonObject propFechaF;
    propFechaF["type"] = "string";
    propFechaF["description"] =
        "Fecha de fin en formato yyyy-MM-dd (opcional; si se omite, consulta "
        "únicamente la fecha de inicio)";
    props["fecha_fin"] = propFechaF;

    QJsonObject propTienda;
    propTienda["type"] = "string";
    propTienda["description"] =
        "Tienda o tiendas a consultar ('todas', 'local', o nombres como "
        "'Casablanca', 'Cervantes', 'Emeicjac', o múltiples 'Cervantes y "
        "Casablanca')";
    props["tienda"] = propTienda;

    QJsonObject propFam;
    propFam["type"] = "string";
    propFam["description"] = "Filtrar por familia o categoría de producto (ej. "
                             "'Digestivos', 'Cosmética', 'no alimentacion')";
    props["familia"] = propFam;

    QJsonObject propFab;
    propFab["type"] = "string";
    propFab["description"] = "Filtrar por fabricante o marca comercial (ej. "
                             "'Santiveri', 'Nova Diet', 'Kenoi')";
    props["fabricante"] = propFab;

    QJsonObject propProd;
    propProd["type"] = "string";
    propProd["description"] = "Filtrar por nombre o código de un producto "
                              "específico (ej. 'Deneurome', 'Colestia')";
    props["producto"] = propProd;

    QJsonObject propDia;
    propDia["type"] = "boolean";
    propDia["description"] =
        "Si es true o si se pide ventas por días / día a día, devuelve la "
        "tabla diaria de ventas de cada fecha del periodo.";
    props["desglosar_por_dia"] = propDia;

    QJsonObject propSerieB;
    propSerieB["type"] = "boolean";
    propSerieB["description"] =
        "Por defecto es FALSE (solo ventas oficiales). Poner TRUE ÚNICAMENTE "
        "si el usuario pide explícitamente ventas consolidadas, serie B o "
        "ventas especiales.";
    props["incluir_serie_b"] = propSerieB;

    QJsonObject params;
    params["type"] = "object";
    params["properties"] = props;
    params["required"] = QJsonArray({"fecha_inicio"});

    QJsonObject tool;
    tool["type"] = "function";
    tool["function"] = func;
    tools.append(tool);
  }

  // 4. Tool: ultimos_arqueos
  {
    QJsonObject func;
    func["name"] = "ultimos_arqueos";
    func["description"] = "Consulta los últimos arqueos de caja realizados "
                          "(totales, ventas efectivo, tarjeta y descuadres).";

    QJsonObject props;
    QJsonObject propLimite;
    propLimite["type"] = "integer";
    propLimite["description"] =
        "Número de arqueos recientes a devolver (por defecto 5)";
    props["limite"] = propLimite;

    QJsonObject propTienda;
    propTienda["type"] = "string";
    propTienda["description"] =
        "Tienda a consultar ('local' o nombre de la tienda)";
    props["tienda"] = propTienda;

    QJsonObject params;
    params["type"] = "object";
    params["properties"] = props;

    QJsonObject tool;
    tool["type"] = "function";
    tool["function"] = func;
    tools.append(tool);
  }

  // 5. Tool: buscar_clientes
  {
    QJsonObject func;
    func["name"] = "buscar_clientes";
    func["description"] =
        "Busca clientes por código, nombre, teléfono o CIF/NIF.";

    QJsonObject props;
    QJsonObject propTermino;
    propTermino["type"] = "string";
    propTermino["description"] = "Nombre, teléfono, NIF o código del cliente";
    props["termino"] = propTermino;

    QJsonObject params;
    params["type"] = "object";
    params["properties"] = props;
    params["required"] = QJsonArray({"termino"});

    QJsonObject tool;
    tool["type"] = "function";
    tool["function"] = func;
    tools.append(tool);
  }

  // 6. Tool: ultimas_compras_cliente
  {
    QJsonObject func;
    func["name"] = "ultimas_compras_cliente";
    func["description"] =
        "Consulta el historial de compras de un cliente ('Sonsoles'), el "
        "ranking de clientes con mayor volumen de compras/gasto ('top', "
        "'ranking'), o los compradores de una marca/producto ('Kenoi').";

    QJsonObject props;
    QJsonObject propCli;
    propCli["type"] = "string";
    propCli["description"] =
        "Nombre del cliente (ej. 'Sonsoles') O 'top' / 'ranking' para ranking "
        "de mayores compradores O marca/producto (ej. 'Kenoi')";
    props["cliente"] = propCli;

    QJsonObject propFab;
    propFab["type"] = "string";
    propFab["description"] =
        "Nombre del fabricante o marca para saber qué clientes compraron "
        "productos de esa marca (ej. 'Kenoi')";
    props["fabricante"] = propFab;

    QJsonObject propProd;
    propProd["type"] = "string";
    propProd["description"] =
        "Nombre o parte del producto para consultar cuándo y cuántas veces lo "
        "ha comprado el cliente (ej. 'Lecidol', 'Colamag')";
    props["producto"] = propProd;

    QJsonObject propFechaI;
    propFechaI["type"] = "string";
    propFechaI["description"] =
        "Fecha de inicio para ranking o compras (formato yyyy-MM-dd)";
    props["fecha_inicio"] = propFechaI;

    QJsonObject propFechaF;
    propFechaF["type"] = "string";
    propFechaF["description"] =
        "Fecha de fin para ranking o compras (formato yyyy-MM-dd)";
    props["fecha_fin"] = propFechaF;

    QJsonObject propAno;
    propAno["type"] = "integer";
    propAno["description"] = "Año concreto a consultar (ej. 2025 o 2026)";
    props["ano"] = propAno;

    QJsonObject propIdCliente;
    propIdCliente["type"] = "integer";
    propIdCliente["description"] = "ID numérico del cliente si se conoce";
    props["id_cliente"] = propIdCliente;

    QJsonObject propLim;
    propLim["type"] = "integer";
    propLim["description"] = "Número máximo de artículos o clientes a devolver "
                             "(por defecto 10 o 5 en rankings)";
    props["limite"] = propLim;

    QJsonObject params;
    params["type"] = "object";
    params["properties"] = props;

    QJsonObject tool;
    tool["type"] = "function";
    tool["function"] = func;
    tools.append(tool);
  }

  // 7. Tool: buscar_por_indicacion
  {
    QJsonObject func;
    func["name"] = "buscar_por_indicacion";
    func["description"] =
        "Busca productos de herbolario recomendados para un síntoma o "
        "necesidad, o que contengan un principio activo o ingrediente "
        "específico (ej. monacolina, levadura de arroz rojo, silimarina, "
        "colesterol, insomnio, articulaciones). Cruza indicaciones, "
        "composición y botánica.";

    QJsonObject props;
    QJsonObject propSintoma;
    propSintoma["type"] = "string";
    propSintoma["description"] =
        "Síntoma, dolencia, principio activo o ingrediente de fitoterapia (ej. "
        "monacolina, levadura arroz, colesterol, insomnio, silimarina, "
        "cúrcuma, articulaciones)";
    props["indicacion"] = propSintoma;

    QJsonObject params;
    params["type"] = "object";
    params["properties"] = props;
    params["required"] = QJsonArray({"indicacion"});

    QJsonObject tool;
    tool["type"] = "function";
    tool["function"] = func;
    tools.append(tool);
  }

  // 8. Tool: productos_mas_vendidos
  {
    QJsonObject func;
    func["name"] = "productos_mas_vendidos";
    func["description"] =
        "Obtiene el ranking de los productos más vendidos (top ventas) por "
        "unidades o importe, filtrando opcionalmente por fabricante/marca (ej. "
        "'Nova Diet'), familia, rango de fechas y tienda.";

    QJsonObject props;
    QJsonObject propFechaI;
    propFechaI["type"] = "string";
    propFechaI["description"] = "Fecha de inicio en formato yyyy-MM-dd";
    props["fecha_inicio"] = propFechaI;

    QJsonObject propFechaF;
    propFechaF["type"] = "string";
    propFechaF["description"] = "Fecha de fin en formato yyyy-MM-dd";
    props["fecha_fin"] = propFechaF;

    QJsonObject propFab;
    propFab["type"] = "string";
    propFab["description"] = "Nombre o parte del fabricante o marca (ej. "
                             "'Kenoi', 'Nova Diet', 'Soria Natural')";
    props["fabricante"] = propFab;

    QJsonObject propAno;
    propAno["type"] = "integer";
    propAno["description"] =
        "Año a consultar (ej. 2026). Ajusta automáticamente fecha_inicio y "
        "fecha_fin a todo el año.";
    props["ano"] = propAno;

    QJsonObject propFam;
    propFam["type"] = "string";
    propFam["description"] =
        "Nombre o parte de la familia del producto (ej. 'Vitaminas y "
        "minerales', 'Plantas'). Admite exclusiones/negaciones (ej. 'no "
        "alimentacion', 'sin alimentacion').";
    props["familia"] = propFam;

    QJsonObject propTerm;
    propTerm["type"] = "string";
    propTerm["description"] = "Texto de búsqueda en el nombre del artículo";
    props["termino"] = propTerm;

    QJsonObject propTienda;
    propTienda["type"] = "string";
    propTienda["description"] =
        "Tienda a consultar: 'todas', 'local', o específica (ej. 'Casablanca', "
        "'Cervantes', 'Emeicjac'). Por defecto 'todas'.";
    props["tienda"] = propTienda;

    QJsonObject propLim;
    propLim["type"] = "integer";
    propLim["description"] =
        "Número máximo de artículos a devolver (por defecto 10)";
    props["limite"] = propLim;

    QJsonObject propDesgMes;
    propDesgMes["type"] = "boolean";
    propDesgMes["description"] =
        "Si es true, devuelve el ranking de los más vendidos desglosado para "
        "cada mes dentro del periodo seleccionado (ej. de enero a diciembre).";
    props["desglosar_por_mes"] = propDesgMes;

    QJsonObject params;
    params["type"] = "object";
    params["properties"] = props;

    QJsonObject tool;
    tool["type"] = "function";
    tool["function"] = func;
    tools.append(tool);
  }

  // 9. Tool: comparativa_ventas
  {
    QJsonObject func;
    func["name"] = "comparativa_ventas";
    func["description"] =
        "Compara las ventas y tickets de un periodo actual frente al periodo "
        "homólogo del año anterior o mes anterior (calculando automáticamente "
        "variaciones en euros y porcentajes matemáticos exactos por tienda y a "
        "nivel global).";

    QJsonObject props;
    QJsonObject propFechaI;
    propFechaI["type"] = "string";
    propFechaI["description"] =
        "Fecha de inicio del periodo actual en formato yyyy-MM-dd (por defecto "
        "inicio del mes actual)";
    props["fecha_inicio"] = propFechaI;

    QJsonObject propFechaF;
    propFechaF["type"] = "string";
    propFechaF["description"] = "Fecha de fin del periodo actual en formato "
                                "yyyy-MM-dd (por defecto la fecha actual/hoy)";
    props["fecha_fin"] = propFechaF;

    QJsonObject propComp;
    propComp["type"] = "string";
    propComp["description"] =
        "Tipo de comparativa: 'ano_anterior' (mismo rango de días del año "
        "pasado, por defecto) o 'mes_anterior'.";
    props["comparar_con"] = propComp;

    QJsonObject propTienda;
    propTienda["type"] = "string";
    propTienda["description"] =
        "Tienda a consultar: 'todas', 'local', o específica (ej. 'Casablanca', "
        "'Cervantes', 'Emeicjac'). Por defecto 'todas'.";
    props["tienda"] = propTienda;

    QJsonObject propSerieB;
    propSerieB["type"] = "boolean";
    propSerieB["description"] =
        "Si es true, incluye las ventas especiales de Serie B además de las "
        "ventas oficiales (Serie A) en la comparativa de ambos periodos. Por "
        "defecto false.";
    props["incluir_serie_b"] = propSerieB;

    QJsonObject params;
    params["type"] = "object";
    params["properties"] = props;

    QJsonObject tool;
    tool["type"] = "function";
    tool["function"] = func;
    tools.append(tool);
  }

  // 10. Tool: ejecutar_consulta_sql
  {
    QJsonObject func;
    func["name"] = "ejecutar_consulta_sql";
    func["description"] =
        "Ejecuta una consulta SQL SELECT (solo lectura) en la base de datos "
        "para análisis avanzados, estadísticas personalizadas, datos "
        "históricos cruzados, rankings o consultas no cubiertas por otras "
        "herramientas.";

    QJsonObject props;
    QJsonObject propQuery;
    propQuery["type"] = "string";
    propQuery["description"] =
        "Consulta SQL SELECT completa y válida a ejecutar (ej. SELECT ... FROM "
        "... WHERE ... GROUP BY ... ORDER BY ... LIMIT ...)";
    props["query"] = propQuery;

    QJsonObject params;
    params["type"] = "object";
    params["properties"] = props;
    params["required"] = QJsonArray({"query"});

    QJsonObject tool;
    tool["type"] = "function";
    tool["function"] = func;
    tools.append(tool);
  }

  // 11. Tool: prevision_cobertura_stock
  {
    QJsonObject func;
    func["name"] = "prevision_cobertura_stock";
    func["description"] =
        "Calcula la venta media mensual (ritmo de unidades/mes vendidas en "
        "cada tienda y global), historial de rotación y cobertura de stock "
        "para un producto (ej. 'Deneurome') o fabricante (ej. 'Nova Diet'). "
        "Determina si el stock en tiendas es suficiente o qué productos están "
        "en riesgo de rotura.";

    QJsonObject props;
    QJsonObject propProd;
    propProd["type"] = "string";
    propProd["description"] =
        "Nombre del producto, marca o fabricante a analizar (ej. 'Deneurome', "
        "'Nova Diet', 'Colestia forte', 'Santiveri')";
    props["producto"] = propProd;

    QJsonObject propFab;
    propFab["type"] = "string";
    propFab["description"] = "Fabricante o marca a analizar en bloque (ej. "
                             "'Nova Diet', 'Santiveri')";
    props["fabricante"] = propFab;

    QJsonObject propMeses;
    propMeses["type"] = "number";
    propMeses["description"] =
        "Número de meses a proyectar (opcional; por defecto calcula "
        "automáticamente hasta final de año)";
    props["meses_proyeccion"] = propMeses;

    QJsonObject params;
    params["type"] = "object";
    params["properties"] = props;

    QJsonObject tool;
    tool["type"] = "function";
    tool["function"] = func;
    tools.append(tool);
  }

  // 12. Tool: consultar_caducidades
  {
    QJsonObject func;
    func["name"] = "consultar_caducidades";
    func["description"] =
        "Consulta la fecha de caducidad y número de lote de artículos o revisa "
        "qué productos van a caducar próximamente en las tiendas.";

    QJsonObject props;
    QJsonObject propProd;
    propProd["type"] = "string";
    propProd["description"] =
        "Nombre, marca o código del producto a consultar caducidad (ej. "
        "'Pilogastril', 'Colestia', '8425652530088'). Si se omite, busca los "
        "productos que caducan antes.";
    props["producto"] = propProd;

    QJsonObject propDias;
    propDias["type"] = "number";
    propDias["description"] = "Días límite para filtrar próximas caducidades "
                              "(opcional, por defecto 365 días)";
    props["dias_limite"] = propDias;

    QJsonObject propTienda;
    propTienda["type"] = "string";
    propTienda["description"] =
        "Tienda a consultar: 'todas', 'local', o específica (ej. 'Casablanca', "
        "'Cervantes', 'Emeicjac'). Por defecto 'todas'.";
    props["tienda"] = propTienda;

    QJsonObject params;
    params["type"] = "object";
    params["properties"] = props;

    QJsonObject tool;
    tool["type"] = "function";
    tool["function"] = func;
    tools.append(tool);
  }

  // 13. Tool: consultar_compras_proveedor
  {
    QJsonObject func;
    func["name"] = "consultar_compras_proveedor";
    func["description"] =
        "Consulta a qué proveedores se ha comprado un artículo o producto, el "
        "histórico de precios de compra (costo), descuentos y márgenes "
        "comerciales. Detecta productos con márgenes bajos o reducidos "
        "comparando PVP vs coste.";

    QJsonObject props;
    QJsonObject propProd;
    propProd["type"] = "string";
    propProd["description"] =
        "Nombre o código del producto a consultar compras o márgenes";
    props["producto"] = propProd;

    QJsonObject propProv;
    propProv["type"] = "string";
    propProv["description"] = "Nombre o ID del proveedor para consultar "
                              "compras (ej. 'Asturdiet', 'FELIUBADALO')";
    props["proveedor"] = propProv;

    QJsonObject propMb;
    propMb["type"] = "boolean";
    propMb["description"] =
        "Si es true o si se pide detectar márgenes bajos/rentabilidad, "
        "devuelve los artículos con menor margen comercial.";
    props["margenes_bajos"] = propMb;

    QJsonObject params;
    params["type"] = "object";
    params["properties"] = props;

    QJsonObject tool;
    tool["type"] = "function";
    tool["function"] = func;
    tools.append(tool);
  }

  // 14. Tool: facturacion_por_horas
  {
    QJsonObject func;
    func["name"] = "facturacion_por_horas";
    func["description"] =
        "Obtiene el ranking del mejor día de la semana (agrupar_por: "
        "'dia_semana'), la evolución mensual (agrupar_por: 'mes'), las franjas "
        "horarias con más facturación (agrupar_por: 'horas') o los productos "
        "vendidos en una franja horaria (agrupar_por: 'productos' o "
        "incluir_productos: true), filtrando por horas, fechas o tienda.";

    QJsonObject props;
    QJsonObject propAgrupar;
    propAgrupar["type"] = "string";
    propAgrupar["description"] =
        "'dia_semana' (mejor día de la semana), 'mes' (evolución mensual), "
        "'horas' (franjas horarias: 10:00-11:00, etc.) o 'productos' (productos "
        "vendidos en la franja horaria). Por defecto 'horas'.";
    props["agrupar_por"] = propAgrupar;

    QJsonObject propHoraI;
    propHoraI["type"] = "string";
    propHoraI["description"] =
        "Hora de inicio opcional para filtrar ventas desde esa hora (ej. '11' "
        "o '11:00').";
    props["hora_inicio"] = propHoraI;

    QJsonObject propHoraF;
    propHoraF["type"] = "string";
    propHoraF["description"] =
        "Hora de fin opcional para filtrar ventas hasta esa hora (ej. '14' o "
        "'14:00').";
    props["hora_fin"] = propHoraF;

    QJsonObject propIncluirProd;
    propIncluirProd["type"] = "boolean";
    propIncluirProd["description"] =
        "Si es true, devuelve el listado de productos vendidos en la franja "
        "horaria indicada (con unidades, importe y tiendas).";
    props["incluir_productos"] = propIncluirProd;

    QJsonObject propLim;
    propLim["type"] = "integer";
    propLim["description"] =
        "Número de resultados a devolver (por defecto 3 en ranking de horas, o "
        "30 al listar productos)";
    props["limite"] = propLim;

    QJsonObject propFechaI;
    propFechaI["type"] = "string";
    propFechaI["description"] =
        "Fecha de inicio opcional en formato yyyy-MM-dd (ej. '2026-01-01')";
    props["fecha_inicio"] = propFechaI;

    QJsonObject propFechaF;
    propFechaF["type"] = "string";
    propFechaF["description"] =
        "Fecha de fin opcional en formato yyyy-MM-dd (ej. '2026-12-31')";
    props["fecha_fin"] = propFechaF;

    QJsonObject propAno;
    propAno["type"] = "integer";
    propAno["description"] = "Año a consultar (ej. 2026)";
    props["ano"] = propAno;

    QJsonObject propTienda;
    propTienda["type"] = "string";
    propTienda["description"] =
        "Tienda a consultar: 'todas', 'local', o específica (ej. 'Casablanca', "
        "'Cervantes', 'Emeicjac'). Por defecto 'todas'.";
    props["tienda"] = propTienda;

    QJsonObject params;
    params["type"] = "object";
    params["properties"] = props;

    QJsonObject tool;
    tool["type"] = "function";
    tool["function"] = func;
    tools.append(tool);
  }

  // 15. Tool: consultar_salidas_tiendas
  {
    QJsonObject func;
    func["name"] = "consultar_salidas_tiendas";
    func["description"] =
        "Consulta la mercancía o productos preparados en salidas/traspasos "
        "entre tiendas o registrados en la tabla salidaGenero_tmp (pendientes) "
        "o salidas (enviadas). Permite ver todo el contenido de "
        "salidaGenero_tmp de una tienda concreta (ej. 'Casablanca', "
        "'Emeicjac', 'Cervantes') o de todas.";

    QJsonObject props;
    QJsonObject propOrigen;
    propOrigen["type"] = "string";
    propOrigen["description"] =
        "Tienda de origen que prepara o envía la salida: 'todas', 'local', o "
        "nombre ('Emeicjac', 'Casablanca', 'Cervantes', 'Sucursal 1'). Por "
        "defecto 'todas'.";
    props["tienda_origen"] = propOrigen;

    QJsonObject propDestino;
    propDestino["type"] = "string";
    propDestino["description"] =
        "Tienda de destino que recibe la mercancía: 'todas' o nombre "
        "('Emeicjac', 'Casablanca', 'Cervantes', 'Sucursal 1'). Opcional.";
    props["tienda_destino"] = propDestino;

    QJsonObject propProd;
    propProd["type"] = "string";
    propProd["description"] =
        "Nombre o código del producto a buscar en las salidas (opcional).";
    props["producto"] = propProd;

    QJsonObject propEstado;
    propEstado["type"] = "string";
    propEstado["description"] =
        "Estado de las salidas: 'pendientes' / 'sin_aceptar' (género en "
        "preparación pendiente de traspaso, por defecto ante preguntas en "
        "presente), 'enviadas' / 'procesadas' (histórico de salidas ya "
        "traspasadas), o 'todas'.";
    props["estado"] = propEstado;

    QJsonObject propSoloPend;
    propSoloPend["type"] = "boolean";
    propSoloPend["description"] =
        "Si es true, busca exclusivamente salidas pendientes sin aceptar o en "
        "preparación (salidaGenero_tmp).";
    props["solo_pendientes"] = propSoloPend;

    QJsonObject propFechaI;
    propFechaI["type"] = "string";
    propFechaI["description"] =
        "Fecha inicial en formato yyyy-MM-dd (opcional).";
    props["fecha_inicio"] = propFechaI;

    QJsonObject propFechaF;
    propFechaF["type"] = "string";
    propFechaF["description"] = "Fecha final en formato yyyy-MM-dd (opcional).";
    props["fecha_fin"] = propFechaF;

    QJsonObject propLim;
    propLim["type"] = "integer";
    propLim["description"] =
        "Límite máximo de resultados a devolver (por defecto 30).";
    props["limite"] = propLim;

    QJsonObject params;
    params["type"] = "object";
    params["properties"] = props;

    QJsonObject tool;
    tool["type"] = "function";
    tool["function"] = func;
    tools.append(tool);
  }

  // 16. Tool: consultar_pedidos
  {
    QJsonObject func;
    func["name"] = "consultar_pedidos";
    func["description"] =
        "Consulta y lista pedidos, albaranes y facturas de compra a proveedores "
        "externos (con número de factura, fecha, tienda, proveedor e importes). "
        "Es la herramienta principal para listar facturas o compras realizadas a "
        "un proveedor o en una tienda. Por defecto busca y muestra ÚNICAMENTE "
        "pedidos/facturas ACEPTADOS/RECIBIDOS (histórico real de compras). "
        "Solo consulta pedidos 'sin_aceptar' / 'pendientes' (borradores de lo "
        "que se va a pedir) si el usuario lo solicita explícitamente.";

    QJsonObject props;
    QJsonObject propEstado;
    propEstado["type"] = "string";
    propEstado["description"] =
        "Estado de los pedidos: 'aceptados' / 'recibidos' (por defecto, "
        "compras reales recibidas), o 'sin_aceptar' / 'pendientes' / "
        "'borrador' (solo cuando el usuario pida explícitamente pedidos "
        "pendientes o borradores de lo que va a pedir). Por defecto "
        "'aceptados'.";
    props["estado"] = propEstado;

    QJsonObject propProv;
    propProv["type"] = "string";
    propProv["description"] =
        "Nombre o ID del proveedor (ej. 'Nova Diet', 'Santiveri', 'Asturdiet', "
        "'FELIUBADALO'). Opcional.";
    props["proveedor"] = propProv;

    QJsonObject propProd;
    propProd["type"] = "string";
    propProd["description"] =
        "Nombre, código o descripción de un producto para buscar pedidos que "
        "lo incluyan (ej. 'Colestia', 'Lecidol'). Opcional.";
    props["producto"] = propProd;

    QJsonObject propIdPed;
    propIdPed["type"] = "string";
    propIdPed["description"] =
        "Número de pedido, albarán o número de factura de compra a consultar "
        "(ej. 'NF26/419', 'SN27693', '45'). Opcional.";
    props["id_pedido"] = propIdPed;

    QJsonObject propFechaI;
    propFechaI["type"] = "string";
    propFechaI["description"] =
        "Fecha de inicio en formato yyyy-MM-dd (opcional).";
    props["fecha_inicio"] = propFechaI;

    QJsonObject propFechaF;
    propFechaF["type"] = "string";
    propFechaF["description"] =
        "Fecha de fin en formato yyyy-MM-dd (opcional).";
    props["fecha_fin"] = propFechaF;

    QJsonObject propTienda;
    propTienda["type"] = "string";
    propTienda["description"] =
        "Tienda a consultar: 'todas', 'local' o nombre específico ('Emeicjac', "
        "'Casablanca', 'Cervantes'). Por defecto 'todas'.";
    props["tienda"] = propTienda;

    QJsonObject propLineas;
    propLineas["type"] = "boolean";
    propLineas["description"] =
        "Si es true, incluye el detalle completo de artículos/líneas de cada "
        "pedido. Por defecto true.";
    props["incluir_lineas"] = propLineas;

    QJsonObject propLim;
    propLim["type"] = "integer";
    propLim["description"] =
        "Número máximo de pedidos a devolver (por defecto 20).";
    props["limite"] = propLim;

    QJsonObject params;
    params["type"] = "object";
    params["properties"] = props;

    QJsonObject tool;
    tool["type"] = "function";
    tool["function"] = func;
    tools.append(tool);
  }

  // 14. Tool: consultar_usuarios
  {
    QJsonObject func;
    func["name"] = "consultar_usuarios";
    func["description"] =
        "Consulta la lista de usuarios, empleados, cajeros o administradores "
        "registrados en el sistema, mostrando su ID, nombre, nombre de usuario "
        "y rol asignado.";

    QJsonObject props;

    QJsonObject propFiltro;
    propFiltro["type"] = "string";
    propFiltro["description"] =
        "Término de búsqueda para filtrar por nombre, usuario o ID (opcional).";
    props["filtro"] = propFiltro;

    QJsonObject propRol;
    propRol["type"] = "integer";
    propRol["description"] =
        "Filtrar por rol: 0 (Administrador), 1 (Encargado/Supervisor), 2 "
        "(Cajero/Vendedor). Opcional.";
    props["rol"] = propRol;

    QJsonObject propLim;
    propLim["type"] = "integer";
    propLim["description"] =
        "Límite máximo de usuarios a devolver (por defecto 50).";
    props["limite"] = propLim;

    QJsonObject params;
    params["type"] = "object";
    params["properties"] = props;

    QJsonObject tool;
    tool["type"] = "function";
    tool["function"] = func;
    tools.append(tool);
  }

  // 15. Tool: ventas_por_usuario
  {
    QJsonObject func;
    func["name"] = "ventas_por_usuario";
    func["description"] =
        "Consulta las ventas, facturación total, número de tickets y ticket "
        "promedio generado por un usuario/empleado concreto o genera un "
        "ranking comparativo de todos los vendedores.";

    QJsonObject props;

    QJsonObject propUsuario;
    propUsuario["type"] = "string";
    propUsuario["description"] =
        "Nombre o ID del usuario a consultar (ej. 'Ladis', 'admin', '1'). Si "
        "se indica 'todos' o se deja vacío, genera un ranking de todos los "
        "usuarios.";
    props["usuario"] = propUsuario;

    QJsonObject propFechaI;
    propFechaI["type"] = "string";
    propFechaI["description"] =
        "Fecha de inicio en formato yyyy-MM-dd (opcional).";
    props["fecha_inicio"] = propFechaI;

    QJsonObject propFechaF;
    propFechaF["type"] = "string";
    propFechaF["description"] =
        "Fecha de fin en formato yyyy-MM-dd (opcional).";
    props["fecha_fin"] = propFechaF;

    QJsonObject propTienda;
    propTienda["type"] = "string";
    propTienda["description"] =
        "Tienda a consultar ('todas', 'local', o nombre específico como "
        "'Casablanca', 'Cervantes', 'Emeicjac').";
    props["tienda"] = propTienda;

    QJsonObject propAgrup;
    propAgrup["type"] = "string";
    propAgrup["description"] =
        "Tipo de agrupación: 'ranking' (comparar vendedores), 'dia' (evolución "
        "diaria), 'mes' (evolución mensual), 'horas' (ventas por franja "
        "horaria), 'dia_semana' (ventas por día de semana).";
    props["agrupar_por"] = propAgrup;

    QJsonObject params;
    params["type"] = "object";
    params["properties"] = props;

    QJsonObject tool;
    tool["type"] = "function";
    tool["function"] = func;
    tools.append(tool);
  }

  // 16. Tool: actividad_usuario
  {
    QJsonObject func;
    func["name"] = "actividad_usuario";
    func["description"] =
        "Consulta la actividad detallada de un usuario o empleado: últimos "
        "tickets cobrados y productos más vendidos por dicho usuario.";

    QJsonObject props;

    QJsonObject propUsuario;
    propUsuario["type"] = "string";
    propUsuario["description"] = "Nombre o ID del usuario / empleado a "
                                 "consultar (obligatorio o buscado).";
    props["usuario"] = propUsuario;

    QJsonObject propFechaI;
    propFechaI["type"] = "string";
    propFechaI["description"] =
        "Fecha de inicio en formato yyyy-MM-dd (opcional).";
    props["fecha_inicio"] = propFechaI;

    QJsonObject propFechaF;
    propFechaF["type"] = "string";
    propFechaF["description"] =
        "Fecha de fin en formato yyyy-MM-dd (opcional).";
    props["fecha_fin"] = propFechaF;

    QJsonObject propTienda;
    propTienda["type"] = "string";
    propTienda["description"] =
        "Tienda a consultar: 'todas', 'local' o nombre específico.";
    props["tienda"] = propTienda;

    QJsonObject propLim;
    propLim["type"] = "integer";
    propLim["description"] =
        "Número máximo de tickets recientes a listar (por defecto 20).";
    props["limite"] = propLim;

    QJsonObject params;
    params["type"] = "object";
    params["properties"] = props;

    QJsonObject tool;
    tool["type"] = "function";
    tool["function"] = func;
    tools.append(tool);
  }

  // 17. Tool: consultar_movimientos_caja
  {
    QJsonObject func;
    func["name"] = "consultar_movimientos_caja";
    func["description"] =
        "Consulta movimientos de DINERO EN EFECTIVO y caja chica (entradas, "
        "salidas, gastos menores, aportes de cambio, retiradas de efectivo). "
        "NO es para stock ni para mercancía.";

    QJsonObject props;

    QJsonObject propTienda;
    propTienda["type"] = "string";
    propTienda["description"] =
        "Tienda a consultar: 'todas', 'local' o nombre específico ('Emeicjac', "
        "'Casablanca', 'Cervantes'). Por defecto 'todas'.";
    props["tienda"] = propTienda;

    QJsonObject propFechaI;
    propFechaI["type"] = "string";
    propFechaI["description"] =
        "Fecha inicial en formato yyyy-MM-dd (opcional).";
    props["fecha_inicio"] = propFechaI;

    QJsonObject propFechaF;
    propFechaF["type"] = "string";
    propFechaF["description"] = "Fecha final en formato yyyy-MM-dd (opcional).";
    props["fecha_fin"] = propFechaF;

    QJsonObject propTipo;
    propTipo["type"] = "string";
    propTipo["description"] =
        "Filtrar por tipo: 'entradas' (aportes/ingresos), 'salidas' "
        "(gastos/retiradas) o 'todas'. Opcional.";
    props["tipo"] = propTipo;

    QJsonObject propConcepto;
    propConcepto["type"] = "string";
    propConcepto["description"] =
        "Término de búsqueda en la descripción o concepto (ej. 'porte', "
        "'cambio', 'limpieza', 'retirada'). Opcional.";
    props["concepto"] = propConcepto;

    QJsonObject propUsuario;
    propUsuario["type"] = "string";
    propUsuario["description"] =
        "Nombre del usuario o cajero que registró el movimiento (opcional).";
    props["usuario"] = propUsuario;

    QJsonObject propLim;
    propLim["type"] = "integer";
    propLim["description"] =
        "Número máximo de movimientos a listar (por defecto 30).";
    props["limite"] = propLim;

    QJsonObject params;
    params["type"] = "object";
    params["properties"] = props;

    QJsonObject tool;
    tool["type"] = "function";
    tool["function"] = func;
    tools.append(tool);
  }

  // 18. Tool: comparativa_stock_tiendas
  {
    QJsonObject func;
    func["name"] = "comparativa_stock_tiendas";
    func["description"] =
        "Compara la distribución de stock de productos entre TODAS las tiendas "
        "físicas de la empresa, detectando roturas de stock y desequilibrios "
        "de inventario para sugerir traspasos o rebalanceos.";

    QJsonObject props;

    QJsonObject propProd;
    propProd["type"] = "string";
    propProd["description"] =
        "Nombre o código del producto a comparar entre tiendas (ej. "
        "'Colestia', 'Deneurome', 'Lecidol').";
    props["producto"] = propProd;

    QJsonObject propFab;
    propFab["type"] = "string";
    propFab["description"] = "Filtrar por marca o fabricante (ej. 'Nova Diet', "
                             "'Santiveri', 'Kenoi'). Opcional.";
    props["fabricante"] = propFab;

    QJsonObject propFam;
    propFam["type"] = "string";
    propFam["description"] = "Filtrar por familia o categoría. Opcional.";
    props["familia"] = propFam;

    QJsonObject propDesbal;
    propDesbal["type"] = "boolean";
    propDesbal["description"] =
        "Si es true, muestra únicamente productos que tienen stock en unas "
        "tiendas pero están agotados en otras. Por defecto false.";
    props["solo_desbalanceados"] = propDesbal;

    QJsonObject propLim;
    propLim["type"] = "integer";
    propLim["description"] =
        "Número máximo de artículos a listar (por defecto 25).";
    props["limite"] = propLim;

    QJsonObject params;
    params["type"] = "object";
    params["properties"] = props;

    QJsonObject tool;
    tool["type"] = "function";
    tool["function"] = func;
    tools.append(tool);
  }

  // 19. Tool: auditoria_descuadres_caja
  {
    QJsonObject func;
    func["name"] = "auditoria_descuadres_caja";
    func["description"] =
        "Audita los arqueos y cierres de caja de todas las tiendas para "
        "detectar descuadres (faltantes o sobrantes de dinero), identificando "
        "tiendas y cajeros con discrepancias recurrentes.";

    QJsonObject props;

    QJsonObject propTienda;
    propTienda["type"] = "string";
    propTienda["description"] = "Tienda a auditar: 'todas', 'local' o nombre "
                                "específico. Por defecto 'todas'.";
    props["tienda"] = propTienda;

    QJsonObject propFechaI;
    propFechaI["type"] = "string";
    propFechaI["description"] =
        "Fecha de inicio en formato yyyy-MM-dd (opcional).";
    props["fecha_inicio"] = propFechaI;

    QJsonObject propFechaF;
    propFechaF["type"] = "string";
    propFechaF["description"] =
        "Fecha de fin en formato yyyy-MM-dd (opcional).";
    props["fecha_fin"] = propFechaF;

    QJsonObject propSoloDesc;
    propSoloDesc["type"] = "boolean";
    propSoloDesc["description"] = "Si es true, lista únicamente los arqueos "
                                  "con descuadre != 0. Por defecto true.";
    props["solo_con_descuadre"] = propSoloDesc;

    QJsonObject propUsuario;
    propUsuario["type"] = "string";
    propUsuario["description"] =
        "Filtrar por cajero o usuario responsable del arqueo. Opcional.";
    props["usuario"] = propUsuario;

    QJsonObject propLim;
    propLim["type"] = "integer";
    propLim["description"] =
        "Número máximo de arqueos a devolver (por defecto 25).";
    props["limite"] = propLim;

    QJsonObject params;
    params["type"] = "object";
    params["properties"] = props;

    QJsonObject tool;
    tool["type"] = "function";
    tool["function"] = func;
    tools.append(tool);
  }

  // 20. Tool: resumen_compras_proveedores
  {
    QJsonObject func;
    func["name"] = "resumen_compras_proveedores";
    func["description"] =
        "Genera estadísticas globales de compras y gastos con PROVEEDORES "
        "EXTERNOS (Santiveri, Nova Diet, etc.): total comprado, volumen en "
        "euros, número de pedidos realizados y productos más adquiridos.";

    QJsonObject props;

    QJsonObject propProv;
    propProv["type"] = "string";
    propProv["description"] =
        "Nombre del proveedor o marca a analizar (opcional).";
    props["proveedor"] = propProv;

    QJsonObject propFechaI;
    propFechaI["type"] = "string";
    propFechaI["description"] =
        "Fecha inicial en formato yyyy-MM-dd (opcional).";
    props["fecha_inicio"] = propFechaI;

    QJsonObject propFechaF;
    propFechaF["type"] = "string";
    propFechaF["description"] = "Fecha final en formato yyyy-MM-dd (opcional).";
    props["fecha_fin"] = propFechaF;

    QJsonObject propTienda;
    propTienda["type"] = "string";
    propTienda["description"] =
        "Tienda destinataria de las compras: 'todas', 'local' o nombre "
        "específico. Por defecto 'todas'.";
    props["tienda"] = propTienda;

    QJsonObject propLim;
    propLim["type"] = "integer";
    propLim["description"] =
        "Número máximo de proveedores a listar en el ranking (por defecto 20).";
    props["limite"] = propLim;

    QJsonObject params;
    params["type"] = "object";
    params["properties"] = props;

    QJsonObject tool;
    tool["type"] = "function";
    tool["function"] = func;
    tools.append(tool);
  }

  // 21. Tool: consultar_traspasos_intertiendas
  {
    QJsonObject func;
    func["name"] = "consultar_traspasos_intertiendas";
    func["description"] =
        "Consulta el histórico consolidado de traspasos de mercancía y salidas "
        "de género ENTRE TIENDAS FÍSICAS de la red (quién envió qué a quién, "
        "volúmenes transferidos y mermas).";

    QJsonObject props;

    QJsonObject propOrigen;
    propOrigen["type"] = "string";
    propOrigen["description"] = "Tienda de origen del envío ('Casablanca', "
                                "'Cervantes', 'Emeicjac', 'todas'). Opcional.";
    props["tienda_origen"] = propOrigen;

    QJsonObject propDestino;
    propDestino["type"] = "string";
    propDestino["description"] =
        "Tienda de destino del traspaso ('Casablanca', 'Cervantes', "
        "'Emeicjac', 'todas'). Opcional.";
    props["tienda_destino"] = propDestino;

    QJsonObject propProd;
    propProd["type"] = "string";
    propProd["description"] =
        "Nombre o código del producto buscado en traspasos. Opcional.";
    props["producto"] = propProd;

    QJsonObject propFechaI;
    propFechaI["type"] = "string";
    propFechaI["description"] =
        "Fecha de inicio en formato yyyy-MM-dd (opcional).";
    props["fecha_inicio"] = propFechaI;

    QJsonObject propFechaF;
    propFechaF["type"] = "string";
    propFechaF["description"] =
        "Fecha de fin en formato yyyy-MM-dd (opcional).";
    props["fecha_fin"] = propFechaF;

    QJsonObject propLim;
    propLim["type"] = "integer";
    propLim["description"] =
        "Límite máximo de transferencias a listar (por defecto 30).";
    props["limite"] = propLim;

    QJsonObject params;
    params["type"] = "object";
    params["properties"] = props;

    QJsonObject tool;
    tool["type"] = "function";
    tool["function"] = func;
    tools.append(tool);
  }

  // 22. Tool: buscar_facturas_compra_articulo
  {
    QJsonObject func;
    func["name"] = "buscar_facturas_compra_articulo";
    func["description"] =
        "Busca líneas de compra de un producto o artículo específico (por EAN o "
        "descripción) o un número de documento concreto en las facturas y "
        "albaranes de proveedores. Para listar las facturas o compras generales "
        "de un proveedor/tienda sin buscar un artículo concreto, usa mejor "
        "'consultar_pedidos'.";

    QJsonObject props;

    QJsonObject propCod;
    propCod["type"] = "string";
    propCod["description"] = "Código de barras / EAN del artículo a buscar en "
                             "las facturas de compra (ej. '8428532230061').";
    props["codigo"] = propCod;

    QJsonObject propProd;
    propProd["type"] = "string";
    propProd["description"] =
        "Nombre o descripción del producto si no se conoce el código exacto "
        "(ej. 'Ecomil almendra nature').";
    props["producto"] = propProd;

    QJsonObject propProv;
    propProv["type"] = "string";
    propProv["description"] = "Nombre o ID del proveedor (ej. 'Biomafer', "
                              "'Bizi-Lur', 'Dispronat'). Opcional.";
    props["proveedor"] = propProv;

    QJsonObject propNumDoc;
    propNumDoc["type"] = "string";
    propNumDoc["description"] = "Número exacto o parcial de factura o albarán "
                                "de compra (ej. 'B26/1793'). Opcional.";
    props["numero_documento"] = propNumDoc;

    QJsonObject propTienda;
    propTienda["type"] = "string";
    propTienda["description"] =
        "Tienda a consultar ('todas', 'local', o nombre específico como "
        "'Casablanca', 'Cervantes', 'Emeicjac'). Por defecto 'todas'.";
    props["tienda"] = propTienda;

    QJsonObject propFechaI;
    propFechaI["type"] = "string";
    propFechaI["description"] =
        "Fecha inicial de factura en formato 'yyyy-MM-dd' (opcional).";
    props["fecha_inicio"] = propFechaI;

    QJsonObject propFechaF;
    propFechaF["type"] = "string";
    propFechaF["description"] =
        "Fecha final de factura en formato 'yyyy-MM-dd' (opcional).";
    props["fecha_fin"] = propFechaF;

    QJsonObject propLim;
    propLim["type"] = "integer";
    propLim["description"] = "Número máximo de líneas/facturas a recuperar "
                             "(por defecto 20, o 1 si se pide 'la última').";
    props["limite"] = propLim;

    QJsonObject params;
    params["type"] = "object";
    params["properties"] = props;

    QJsonObject tool;
    tool["type"] = "function";
    tool["function"] = func;
    tools.append(tool);
  }

  // 23. Tool: consultar_vales_clientes
  {
    QJsonObject func;
    func["name"] = "consultar_vales_clientes";
    func["description"] =
        "Consulta los vales de descuento o saldos a favor pendientes de "
        "canjear de los clientes (importe, cliente, teléfono, fecha de emisión "
        "y estado). Permite listar todos los clientes con vales pendientes de "
        "canjear o filtrar por cliente concreto.";

    QJsonObject props;

    QJsonObject propCli;
    propCli["type"] = "string";
    propCli["description"] =
        "Nombre, teléfono, DNI o ID del cliente para consultar sus vales "
        "(opcional, si se omite devuelve todos los clientes con vales).";
    props["cliente"] = propCli;

    QJsonObject propEst;
    propEst["type"] = "string";
    propEst["description"] =
        "Estado del vale: 'pendientes' (por defecto, activos pendientes de "
        "canjear), 'usados' o 'todos'.";
    props["estado"] = propEst;

    QJsonObject propTienda;
    propTienda["type"] = "string";
    propTienda["description"] = "Tienda a consultar ('todas', 'local', o "
                                "específica). Por defecto 'todas'.";
    props["tienda"] = propTienda;

    QJsonObject propLim;
    propLim["type"] = "integer";
    propLim["description"] =
        "Número máximo de vales a listar (por defecto 30).";
    props["limite"] = propLim;

    QJsonObject params;
    params["type"] = "object";
    params["properties"] = props;

    QJsonObject tool;
    tool["type"] = "function";
    tool["function"] = func;
    tools.append(tool);
  }

  // 24. Tool: consultar_encargos_clientes
  {
    QJsonObject func;
    func["name"] = "consultar_encargos_clientes";
    func["description"] =
        "Consulta los encargos de clientes registrados en cada tienda (estado: "
        "Pendiente, Recibido, Entregado o Cancelado, cliente, teléfono, "
        "artículos encargados, anticipo, forma de pago y notas). Úsala SIEMPRE "
        "que pregunten por encargos en las tiendas.";

    QJsonObject props;

    QJsonObject propEst;
    propEst["type"] = "string";
    propEst["description"] =
        "Estado del encargo: 'pendientes' (por defecto, incluye Pendiente y "
        "Recibido), 'pendiente', 'recibido', 'entregado', 'cancelado' o "
        "'todos'.";
    props["estado"] = propEst;

    QJsonObject propTienda;
    propTienda["type"] = "string";
    propTienda["description"] =
        "Tienda a consultar ('todas', 'local', o nombre específico como "
        "'Emeicjac', 'Casablanca', 'Cervantes'). Por defecto 'todas'.";
    props["tienda"] = propTienda;

    QJsonObject propCli;
    propCli["type"] = "string";
    propCli["description"] =
        "Nombre, apellidos, teléfono o ID del cliente (opcional).";
    props["cliente"] = propCli;

    QJsonObject propProd;
    propProd["type"] = "string";
    propProd["description"] =
        "Código o descripción del producto encargado (opcional).";
    props["producto"] = propProd;

    QJsonObject propFI;
    propFI["type"] = "string";
    propFI["description"] =
        "Fecha de inicio opcional en formato 'yyyy-MM-dd'.";
    props["fecha_inicio"] = propFI;

    QJsonObject propFF;
    propFF["type"] = "string";
    propFF["description"] =
        "Fecha de fin opcional en formato 'yyyy-MM-dd'.";
    props["fecha_fin"] = propFF;

    QJsonObject propLim;
    propLim["type"] = "integer";
    propLim["description"] =
        "Número máximo de encargos a devolver (por defecto 30).";
    props["limite"] = propLim;

    QJsonObject params;
    params["type"] = "object";
    params["properties"] = props;
    func["parameters"] = params;

    QJsonObject tool;
    tool["type"] = "function";
    tool["function"] = func;
    tools.append(tool);
  }

  // 25. Tool: consultar_facturas_proveedores
  {
    QJsonObject func;
    func["name"] = "consultar_facturas_proveedores";
    func["description"] =
        "Consulta facturas de proveedores en la nube o en la tienda local "
        "con su estado de pago (pagada/pendiente), fecha de factura, fecha de "
        "vencimiento, importes (base, IVA, RE, total), proveedor y resumen de "
        "totales pendientes y vencidos.";

    QJsonObject props;

    QJsonObject propEst;
    propEst["type"] = "string";
    propEst["description"] =
        "Filtro de estado: 'pendientes', 'pagadas', 'vencidas', "
        "'proximos_7_dias', 'proximos_30_dias' o 'todas'.";
    props["estado"] = propEst;

    QJsonObject propTienda;
    propTienda["type"] = "string";
    propTienda["description"] =
        "Tienda a consultar ('todas', 'local', o nombre específico como "
        "'Emeicjac', 'Casablanca', 'Cervantes'). Por defecto 'todas'.";
    props["tienda"] = propTienda;

    QJsonObject propProv;
    propProv["type"] = "string";
    propProv["description"] =
        "Nombre o ID del proveedor (ej. 'Biomafer', 'Feliubadalo'). Opcional.";
    props["proveedor"] = propProv;

    QJsonObject propNum;
    propNum["type"] = "string";
    propNum["description"] =
        "Número exacto o parcial de factura a buscar (opcional).";
    props["numero_factura"] = propNum;

    QJsonObject propImp;
    propImp["type"] = "number";
    propImp["description"] =
        "Importe exacto o aproximado a buscar en total o base (opcional).";
    props["importe"] = propImp;

    QJsonObject propFI;
    propFI["type"] = "string";
    propFI["description"] =
        "Fecha de inicio opcional en formato 'yyyy-MM-dd'.";
    props["fecha_inicio"] = propFI;

    QJsonObject propFF;
    propFF["type"] = "string";
    propFF["description"] =
        "Fecha de fin opcional en formato 'yyyy-MM-dd'.";
    props["fecha_fin"] = propFF;

    QJsonObject propFiltrarPor;
    propFiltrarPor["type"] = "string";
    propFiltrarPor["description"] =
        "Campo de fecha al aplicar fecha_inicio/fecha_fin: 'fecha_factura' "
        "(por defecto) o 'vencimiento'.";
    props["filtrar_por"] = propFiltrarPor;

    QJsonObject propLim;
    propLim["type"] = "integer";
    propLim["description"] =
        "Número máximo de facturas detalladas a listar (por defecto 40).";
    props["limite"] = propLim;

    QJsonObject params;
    params["type"] = "object";
    params["properties"] = props;
    func["parameters"] = params;

    QJsonObject tool;
    tool["type"] = "function";
    tool["function"] = func;
    tools.append(tool);
  }

  // 1. Filtrar las herramientas según los permisos del usuario activo
  QJsonArray toolsAutorizadas;
  for (const QJsonValue &tv : tools) {
    QString nom =
        tv.toObject().value("function").toObject().value("name").toString();
    if (tienePermisoParaTool(nom)) {
      toolsAutorizadas.append(tv);
    }
  }

  // 2. Si no hubo coincidencia temática específica o la consulta era genérica,
  // devolver todas las herramientas autorizadas
  if (herramientasPermitidas.isEmpty()) {
    return toolsAutorizadas;
  }

  // 3. Filtrar únicamente los esquemas de herramientas autorizados por permisos
  // y por el router de intenciones
  QJsonArray toolsFiltradas;
  for (const QJsonValue &tv : toolsAutorizadas) {
    QString nom =
        tv.toObject().value("function").toObject().value("name").toString();
    if (herramientasPermitidas.contains(nom)) {
      toolsFiltradas.append(tv);
    }
  }

  qDebug() << "AsistenteIA: Router semántico activó" << toolsFiltradas.size()
           << "de" << toolsAutorizadas.size()
           << "herramientas autorizadas para petición:"
           << peticionUsuario.left(45);

  return toolsFiltradas.isEmpty() ? toolsAutorizadas : toolsFiltradas;
}

/**
 * @brief Consulta la lista de modelos locales a Ollama vía GET /api/tags.
 */
void AsistenteIA::consultarModelosDisponibles() {
  QUrl url(m_baseUrl + "/api/tags");
  QNetworkRequest request(url);
  request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");

  QNetworkReply *reply = m_netManager->get(request);
  connect(reply, &QNetworkReply::finished, this,
          [this, reply]() { onTagsReplyFinished(reply); });
}

/**
 * @brief Procesa la respuesta de /api/tags y emite la lista de modelos.
 */
void AsistenteIA::onTagsReplyFinished(QNetworkReply *reply) {
  reply->deleteLater();

  if (reply->error() != QNetworkReply::NoError) {
    emit errorOcurrido(QString("Error conectando con Ollama en %1: %2")
                           .arg(m_baseUrl, reply->errorString()));
    return;
  }

  QByteArray data = reply->readAll();
  QJsonDocument doc = QJsonDocument::fromJson(data);
  if (!doc.isObject()) {
    emit errorOcurrido("Respuesta inválida al consultar modelos en Ollama.");
    return;
  }

  QJsonArray modelsArray = doc.object().value("models").toArray();
  QStringList nombresModelos;
  for (const QJsonValue &val : modelsArray) {
    QString name = val.toObject().value("name").toString();
    if (!name.isEmpty()) {
      nombresModelos.append(name);
    }
  }

  emit modelosRecibidos(nombresModelos);
}

/**
 * @brief Envía un nuevo mensaje del usuario a la IA.
 */
void AsistenteIA::enviarMensaje(const QString &mensajeUsuario) {
  if (m_procesando) {
    emit errorOcurrido(
        "El asistente ya está procesando una consulta. Espera un momento.");
    return;
  }

  QString texto = mensajeUsuario.trimmed();
  if (texto.isEmpty())
    return;

  // Registrar datos para auditoría y logs
  m_peticionActual = texto;
  m_tiempoInicioMs = QDateTime::currentMSecsSinceEpoch();
  m_herramientasUsadasPeticion.clear();
  m_ultimoLogId = 0;

  // Añadir mensaje del usuario al historial
  QJsonObject userMsg;
  userMsg["role"] = "user";
  userMsg["content"] = texto;
  m_historial.append(userMsg);

  m_procesando = true;
  m_profundidadToolCalls = 0;
  emit estadoCambiado("Pensando...");

  enviarPeticionChat();
}

/**
 * @brief Envía la petición POST /api/chat a Ollama con el estado actual.
 */
void AsistenteIA::enviarPeticionChat() {
  QUrl url(m_baseUrl + "/api/chat");
  QNetworkRequest request(url);
  request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
  request.setTransferTimeout(
      180000); // 180 segundos de timeout máximo para modelos locales en CPU/GPU

  // Refrescar siempre el mensaje de sistema inicial con la fecha y hora en vivo
  // (formato yyyy-MM-dd) Esto evita que la IA asuma fechas antiguas si el TPV
  // se mantiene abierto de un día para otro
  QJsonObject sysMsg = construirMensajeSistema();
  if (!m_historial.isEmpty() &&
      m_historial.first().toObject().value("role").toString() == "system") {
    m_historial[0] = sysMsg;
  } else {
    m_historial.prepend(sysMsg);
  }

  // Sanear historial:
  // 1. Conservar siempre el mensaje de sistema inicial (índice 0).
  // 2. Mantener una ventana móvil de los últimos 10 mensajes para evitar
  // saturación de memoria.
  // 3. Filtrar respuestas genéricas repetitivas para que no contaminen los
  // siguientes turnos.
  QJsonArray historialSano;
  historialSano.append(m_historial.first()); // Mensaje de sistema en vivo

  int totalMsgs = m_historial.size();
  int inicioVentana = qMax(1, totalMsgs - 10); // Últimos 10 mensajes

  for (int i = inicioVentana; i < totalMsgs; ++i) {
    QJsonObject m = m_historial[i].toObject();
    QString mContent = m.value("content").toString().trimmed();
    QJsonArray mTools = m.value("tool_calls").toArray();
    QString role = m.value("role").toString();

    if (mContent.isEmpty() && mTools.isEmpty()) {
      continue; // Omitir mensajes vacíos
    }

    // Si es un mensaje antiguo del asistente con frases genéricas vacías,
    // omitirlo del contexto
    if (role == "assistant" && mTools.isEmpty() && i < totalMsgs - 1) {
      if (mContent.contains("He procesado los datos", Qt::CaseInsensitive) ||
          mContent.contains("Consulta completada", Qt::CaseInsensitive)) {
        continue;
      }
    }

    historialSano.append(m);
  }

  // Asegurar que usamos el modelo centralizado activo
  QString modeloCentral = obtenerModeloCentralizado();
  if (!modeloCentral.isEmpty()) {
    m_modelo = modeloCentral;
  }

  QJsonObject payload;
  payload["model"] = m_modelo;
  payload["messages"] = historialSano;
  payload["stream"] = false;
  // Solo enviar herramientas en el primer turno; en el segundo paso forzar
  // síntesis de respuesta
  if (m_profundidadToolCalls == 0) {
    payload["tools"] = construirDefinicionHerramientas(m_peticionActual);
  }
  payload["keep_alive"] = "24h"; // Mantiene el modelo cargado en memoria
                                 // RAM/VRAM para responder al instante

  // Parámetros de inferencia para respuestas deterministas y tablas largas sin
  // truncar
  QJsonObject options;
  options["temperature"] = 0.2;
  options["top_p"] = 0.9;
  options["repeat_penalty"] =
      1.03; // repeat_penalty bajo (1.03) para NO penalizar tablas largas ni
            // códigos/marcas repetidos
  options["repeat_last_n"] = 64;
  options["num_predict"] = 6000; // 6000 tokens: Permite respuestas extensas y
                                 // tablas completas sin cortes

  // Tamaño de contexto configurado de forma centralizada (por defecto 32768
  // tokens)
  options["num_ctx"] = obtenerNumCtxCentralizado();
  payload["options"] = options;

  QByteArray jsonData = QJsonDocument(payload).toJson(QJsonDocument::Compact);

  m_replyActual = m_netManager->post(request, jsonData);
  connect(m_replyActual.data(), &QNetworkReply::finished, this, [this]() {
    if (m_replyActual) {
      onChatReplyFinished(m_replyActual.data());
    }
  });
}

/**
 * @brief Cancela la petición HTTP en curso hacia Ollama si estuviera activa y
 * libera el estado de procesamiento.
 */
void AsistenteIA::cancelarConsulta() {
  if (m_replyActual) {
    if (m_replyActual->isRunning()) {
      m_replyActual->abort();
    }
    m_replyActual = nullptr;
  }
  m_procesando = false;
  emit estadoCambiado("Consulta cancelada");
}

/**
 * @brief Comprueba si una respuesta de la IA es evasiva, vacía o un saludo
 * inoportuno.
 */
static bool esRespuestaEvasiva(const QString &t) {
  QString s = t.trimmed().toLower();
  if (s.isEmpty() || s == "consulta completada." ||
      s == "consulta completada" || s == "consulta completada con éxito.")
    return true;
  if (s.contains("estoy listo para ayudarte") ||
      s.contains("soy su asistente") || s.contains("soy tu asistente") ||
      s.contains("no se ha proporcionado") ||
      s.contains("ningún dato previo") ||
      s.contains("¿en qué te puedo ayudar") ||
      s.contains("¿en qué puedo ayudar") || s.contains("en qué área puedo") ||
      s.contains("he procesado los datos") ||
      s.contains("recuerde que para obtener")) {
    return true;
  }
  return false;
}

/**
 * @brief Inspecciona las respuestas de las herramientas del turno y
 * valida/corrige los enlaces articulo:// asegurando que cada producto citado
 * tenga su código de barras real exacto y autoenlazando menciones sin enlace.
 */
static QString
corregirYEnriquecerEnlacesArticulos(const QString &textoOriginal,
                                    const QJsonArray &historial) {
  if (textoOriginal.isEmpty())
    return textoOriginal;

  // 1. Recopilar pares (nombre/descripcion -> codigo) y (codigo -> descripcion)
  // de los resultados JSON de las herramientas
  QMap<QString, QString> descACodigo;       // Normalizado minúsculas -> código
  QMap<QString, QString> descExactaACodigo; // Descripción original -> código
  QMap<QString, QString> codigoADesc;

  static const QRegularExpression rxJsonBlock("```json\\s*([\\s\\S]*?)\\s*```");

  std::function<void(const QJsonValue &)> extraerPares =
      [&](const QJsonValue &val) {
        if (val.isObject()) {
          QJsonObject obj = val.toObject();
          QString cod = obj.value("codigo").toVariant().toString().trimmed();
          if (cod.isEmpty())
            cod = obj.value("cod").toVariant().toString().trimmed();
          if (cod.isEmpty())
            cod = obj.value("codigo_articulo").toVariant().toString().trimmed();

          QString nom = obj.value("producto").toVariant().toString().trimmed();
          if (nom.isEmpty())
            nom = obj.value("nombre").toVariant().toString().trimmed();
          if (nom.isEmpty())
            nom = obj.value("descripcion").toVariant().toString().trimmed();

          if (!cod.isEmpty() && !nom.isEmpty()) {
            descACodigo[nom.toLower()] = cod;
            descExactaACodigo[nom] = cod;
            codigoADesc[cod] = nom;
          }

          for (auto it = obj.begin(); it != obj.end(); ++it) {
            if (it.value().isArray() || it.value().isObject()) {
              extraerPares(it.value());
            }
          }
        } else if (val.isArray()) {
          for (const QJsonValue &v : val.toArray()) {
            extraerPares(v);
          }
        }
      };

  for (int i = historial.size() - 1; i >= 0; --i) {
    QJsonObject msg = historial[i].toObject();
    if (msg.value("role").toString() == "tool") {
      QString c = msg.value("content").toString();
      QRegularExpressionMatchIterator it = rxJsonBlock.globalMatch(c);
      bool encontrado = false;
      while (it.hasNext()) {
        encontrado = true;
        QRegularExpressionMatch m = it.next();
        QByteArray raw = m.captured(1).toUtf8();
        QJsonDocument doc = QJsonDocument::fromJson(raw);
        if (doc.isObject())
          extraerPares(doc.object());
        else if (doc.isArray())
          extraerPares(doc.array());
      }
      if (!encontrado && !c.contains("```")) {
        QJsonDocument doc = QJsonDocument::fromJson(c.toUtf8());
        if (doc.isObject())
          extraerPares(doc.object());
        else if (doc.isArray())
          extraerPares(doc.array());
      }
    }
  }

  if (descACodigo.isEmpty()) {
    return textoOriginal;
  }

  QString texto = textoOriginal;

  // 2. Corregir enlaces existentes [Nombre](articulo://CODIGO) donde CODIGO no
  // coincida con el artículo real
  static const QRegularExpression rxArtLink(
      R"(\[([^\]]+)\]\(articulo:\/\/([^\)]+)\))");
  QString textoCorregido;
  int ultimoIdx = 0;
  QRegularExpressionMatchIterator matchIt = rxArtLink.globalMatch(texto);
  while (matchIt.hasNext()) {
    QRegularExpressionMatch m = matchIt.next();
    textoCorregido += texto.mid(ultimoIdx, m.capturedStart() - ultimoIdx);

    QString nombre = m.captured(1).trimmed();
    QString codActual = m.captured(2).trimmed();
    QString codCorrecto = codActual;
    QString nombreNorm = nombre.toLower();

    bool esCodigoBarra = true;
    for (QChar ch : nombre) {
      if (!ch.isDigit()) {
        esCodigoBarra = false;
        break;
      }
    }

    if (!esCodigoBarra) {
      if (descACodigo.contains(nombreNorm)) {
        codCorrecto = descACodigo.value(nombreNorm);
      } else {
        for (auto it = descACodigo.begin(); it != descACodigo.end(); ++it) {
          if (it.key().length() >= 5 && (nombreNorm.contains(it.key()) ||
                                         it.key().contains(nombreNorm))) {
            codCorrecto = it.value();
            break;
          }
        }
      }
    }

    textoCorregido += QString("[%1](articulo://%2)").arg(nombre, codCorrecto);
    ultimoIdx = m.capturedEnd();
  }
  textoCorregido += texto.mid(ultimoIdx);
  texto = textoCorregido;

  // 3. Auto-enlace de artículos devueltos por la herramienta que se hayan
  // mencionado como texto plano (sin enlace)
  QList<QString> placeholders;
  static const QRegularExpression rxCualquierEnlace(R"(\[[^\]]+\]\([^\)]+\))");
  int phIndex = 0;

  QRegularExpressionMatchIterator phIt = rxCualquierEnlace.globalMatch(texto);
  QString textoConPlaceholders;
  int lastPhPos = 0;
  while (phIt.hasNext()) {
    QRegularExpressionMatch m = phIt.next();
    textoConPlaceholders += texto.mid(lastPhPos, m.capturedStart() - lastPhPos);
    QString placeholder = QString("@@@LINK_PLACEHOLDER_%1@@@").arg(phIndex++);
    placeholders.append(m.captured(0));
    textoConPlaceholders += placeholder;
    lastPhPos = m.capturedEnd();
  }
  textoConPlaceholders += texto.mid(lastPhPos);

  // Ordenar descripciones por longitud descendente para evitar solapamientos
  QStringList nombresOrdenados = descExactaACodigo.keys();
  std::sort(nombresOrdenados.begin(), nombresOrdenados.end(),
            [](const QString &a, const QString &b) {
              return a.length() > b.length();
            });

  for (const QString &nom : nombresOrdenados) {
    if (nom.length() < 5)
      continue; // Evitar términos ambiguos o demasiado genéricos
    QString cod = descExactaACodigo.value(nom);

    QRegularExpression rxNom(QRegularExpression::escape(nom),
                             QRegularExpression::CaseInsensitiveOption);
    if (textoConPlaceholders.contains(rxNom)) {
      QString replacement = QString("[%1](articulo://%2)").arg(nom, cod);
      textoConPlaceholders.replace(rxNom, replacement);
    }
  }

  // Restaurar enlaces originales protegidos
  for (int i = 0; i < placeholders.size(); ++i) {
    QString placeholder = QString("@@@LINK_PLACEHOLDER_%1@@@").arg(i);
    textoConPlaceholders.replace(placeholder, placeholders[i]);
  }

  return textoConPlaceholders;
}

/**
 * @brief Procesa la respuesta de /api/chat (mensajes de texto o llamadas a
 * herramientas).
 */
void AsistenteIA::onChatReplyFinished(QNetworkReply *reply) {
  if (m_replyActual == reply) {
    m_replyActual = nullptr;
  }
  reply->deleteLater();

  if (reply->error() == QNetworkReply::OperationCanceledError) {
    m_procesando = false;
    emit estadoCambiado("Listo");
    return;
  }

  if (reply->error() != QNetworkReply::NoError) {
    m_procesando = false;
    emit estadoCambiado("Error");
    QString errStr =
        QString("Error en consulta a Ollama: %1").arg(reply->errorString());
    int tiempoMs =
        (m_tiempoInicioMs > 0)
            ? (int)(QDateTime::currentMSecsSinceEpoch() - m_tiempoInicioMs)
            : 0;
    int idTienda = conf ? conf->getIdTienda() : 1;
    QString usuario = conf ? conf->getUsuario() : "Ladis";
    m_ultimoLogId = guardarLogPeticion(
        m_peticionActual, errStr, m_herramientasUsadasPeticion, tiempoMs,
        idTienda, usuario, m_modelo, -1, "Error de comunicación con Ollama");
    emit errorOcurrido(errStr);
    return;
  }

  QByteArray data = reply->readAll();
  QJsonDocument doc = QJsonDocument::fromJson(data);
  if (!doc.isObject()) {
    m_procesando = false;
    emit estadoCambiado("Error");
    QString errStr = "Respuesta de Ollama no tiene formato JSON válido.";
    int tiempoMs =
        (m_tiempoInicioMs > 0)
            ? (int)(QDateTime::currentMSecsSinceEpoch() - m_tiempoInicioMs)
            : 0;
    int idTienda = conf ? conf->getIdTienda() : 1;
    QString usuario = conf ? conf->getUsuario() : "Ladis";
    m_ultimoLogId = guardarLogPeticion(
        m_peticionActual, errStr, m_herramientasUsadasPeticion, tiempoMs,
        idTienda, usuario, m_modelo, -1, "Formato JSON no válido");
    emit errorOcurrido(errStr);
    return;
  }

  QJsonObject root = doc.object();
  QJsonObject message = root.value("message").toObject();
  QString role = message.value("role").toString();
  QString content = message.value("content").toString();
  QJsonArray toolCalls = message.value("tool_calls").toArray();

  // Fallback inteligente: si Ollama devolvió el tool call embebido en texto
  // Soporta:
  // 1. Sintaxis de función: iNdExing tool_name({"arg": ...}) iNdEx,
  // <tool_call>tool_name({...})</tool_call>, tool_name({...})
  // 2. Sintaxis JSON: {"name": "...", "arguments": {...}} o {"function":
  // {"name": ...}}
  if (toolCalls.isEmpty() && !content.isEmpty()) {
    // 1. Intentar formato function-call: ej. iNdExing tool_name({"arg": "val"})
    // iNdEx
    static const QRegularExpression rxFunc(
        R"((?:iNdExing|<tool_call>|\[TOOL_CALL\]|call:)?\s*([a-zA-Z0-9_]{3,})\s*\(\s*(\{))",
        QRegularExpression::MultilineOption);

    QRegularExpressionMatchIterator it = rxFunc.globalMatch(content);
    while (it.hasNext()) {
      QRegularExpressionMatch m = it.next();
      QString toolName = m.captured(1).trimmed();
      int startBrace = m.capturedStart(2);

      // Buscar la llave de cierre balanceada considerando cadenas
      // entrecomilladas y escapes
      int depth = 0;
      bool inStr = false;
      bool escape = false;
      int endBrace = -1;
      for (int i = startBrace; i < content.length(); ++i) {
        QChar ch = content.at(i);
        if (escape) {
          escape = false;
          continue;
        }
        if (ch == '\\') {
          escape = true;
          continue;
        }
        if (ch == '"') {
          inStr = !inStr;
          continue;
        }
        if (!inStr) {
          if (ch == '{') {
            depth++;
          } else if (ch == '}') {
            depth--;
            if (depth == 0) {
              endBrace = i;
              break;
            }
          }
        }
      }

      if (endBrace != -1) {
        QString jsonSub = content.mid(startBrace, endBrace - startBrace + 1);
        QJsonDocument subDoc = QJsonDocument::fromJson(jsonSub.toUtf8());
        if (subDoc.isObject()) {
          QJsonObject parsedArgs = subDoc.object();
          QJsonObject synthFunc;
          synthFunc["name"] = toolName;
          synthFunc["arguments"] = parsedArgs;
          QJsonObject synthTc;
          synthTc["function"] = synthFunc;
          toolCalls.append(synthTc);
        }
      }
    }

    // 2. Si no se detectó llamada a función, intentar JSON embebido (ej.
    // {"name": "...", "arguments": ...})
    if (toolCalls.isEmpty()) {
      int idxJson = content.indexOf("{\"name\"");
      if (idxJson == -1)
        idxJson = content.indexOf("{\"function\"");
      if (idxJson == -1)
        idxJson = content.indexOf("{\"tool\"");

      if (idxJson != -1) {
        // Balancear llaves desde idxJson
        int depth = 0;
        bool inStr = false;
        bool escape = false;
        int endBrace = -1;
        for (int i = idxJson; i < content.length(); ++i) {
          QChar ch = content.at(i);
          if (escape) {
            escape = false;
            continue;
          }
          if (ch == '\\') {
            escape = true;
            continue;
          }
          if (ch == '"') {
            inStr = !inStr;
            continue;
          }
          if (!inStr) {
            if (ch == '{') {
              depth++;
            } else if (ch == '}') {
              depth--;
              if (depth == 0) {
                endBrace = i;
                break;
              }
            }
          }
        }

        if (endBrace != -1) {
          QString jsonSub = content.mid(idxJson, endBrace - idxJson + 1);
          QJsonDocument subDoc = QJsonDocument::fromJson(jsonSub.toUtf8());
          if (subDoc.isObject()) {
            QJsonObject subObj = subDoc.object();
            QString toolName = subObj.value("name").toString();
            if (toolName.isEmpty() && subObj.contains("function")) {
              toolName =
                  subObj.value("function").toObject().value("name").toString();
            }
            if (!toolName.isEmpty()) {
              QJsonObject parsedArgs = subObj.value("arguments").toObject();
              if (parsedArgs.isEmpty() &&
                  subObj.value("arguments").isString()) {
                parsedArgs = QJsonDocument::fromJson(
                                 subObj.value("arguments").toString().toUtf8())
                                 .object();
              }
              QJsonObject synthFunc;
              synthFunc["name"] = toolName;
              synthFunc["arguments"] = parsedArgs;
              QJsonObject synthTc;
              synthTc["function"] = synthFunc;
              toolCalls.append(synthTc);
            }
          }
        }
      }
    }

    // Si se recuperaron tool calls sintetizados, limpiar el content en crudo
    // para ejecutar la herramienta
    if (!toolCalls.isEmpty()) {
      message["tool_calls"] = toolCalls;
      message["content"] = "";
    }
  }

  // Solo guardar en historial si aporta contenido o llamadas a herramientas
  if (!content.trimmed().isEmpty() || !toolCalls.isEmpty()) {
    m_historial.append(message);
  }

  // Caso 1: La IA solicita ejecutar una o más herramientas (Tool Calls)
  if (!toolCalls.isEmpty()) {
    emit estadoCambiado("Consultando base de datos...");

    // Ejecutar hasta un máximo de 2 herramientas para evitar saturar el
    // contexto de la CPU
    int ejecutadas = 0;
    QSet<QString> herramientasLlamadas;

    for (const QJsonValue &tcVal : toolCalls) {
      if (ejecutadas >= 2)
        break;
      QJsonObject tc = tcVal.toObject();
      QJsonObject func = tc.value("function").toObject();
      QString funcName = func.value("name").toString();
      QJsonObject args = func.value("arguments").toObject();

      // Si es la misma herramienta con argumentos idénticos, omitir duplicado
      QString firma =
          funcName + "_" +
          QString::fromUtf8(QJsonDocument(args).toJson(QJsonDocument::Compact));
      if (herramientasLlamadas.contains(firma))
        continue;
      herramientasLlamadas.insert(firma);

      if (!m_herramientasUsadasPeticion.contains(funcName)) {
        m_herramientasUsadasPeticion.append(funcName);
      }

      qDebug() << "AsistenteIA: Tool call solicitada por IA:" << funcName
               << "Args:" << args;
      emit herramientaEjecutada(funcName,
                                QString("Consultando: %1").arg(funcName));

      // Ejecutar la herramienta en C++
      QJsonObject resultado = ejecutarHerramienta(funcName, args);
      qDebug() << "AsistenteIA: Resultado Tool:" << resultado;

      // Inyectar el resultado como mensaje con rol nativo 'tool' (estándar
      // Ollama y óptimo para Qwen)
      QJsonObject toolMsg;
      toolMsg["role"] = "tool";
      toolMsg["name"] = funcName;
      toolMsg["content"] = QString::fromUtf8(
          QJsonDocument(resultado).toJson(QJsonDocument::Compact));
      m_historial.append(toolMsg);
      ejecutadas++;
    }

    m_profundidadToolCalls++;
    // Volver a enviar a Ollama para que sintetice la respuesta final en
    // lenguaje natural
    enviarPeticionChat();
    return;
  }

  // Caso 2: Respuesta final de texto completada
  // Detección de respuesta evasiva o saludo inoportuno tras haber ejecutado
  // herramientas
  if (m_profundidadToolCalls > 0 && esRespuestaEvasiva(content)) {
    // Generar síntesis directa a partir del JSON de la última herramienta
    for (int i = m_historial.size() - 1; i >= 0; --i) {
      QJsonObject m = m_historial[i].toObject();
      QString strContent = m.value("content").toString();
      int idxJson = strContent.indexOf("```json");
      if (idxJson != -1) {
        int start = idxJson + 7;
        int end = strContent.indexOf("```", start);
        if (end > start) {
          strContent = strContent.mid(start, end - start).trimmed();
        }
      }
      QJsonObject resTool =
          QJsonDocument::fromJson(strContent.toUtf8()).object();
      if (resTool.isEmpty())
        continue;
      QString tipo = resTool.value("tipo_resultado").toString();

      if (tipo == "pedidos_proveedores") {
        QJsonArray pend =
            resTool.value("pedidos_sin_aceptar_pendientes").toArray();
        QJsonArray acep =
            resTool.value("pedidos_aceptados_procesados").toArray();

        if (pend.isEmpty() && acep.isEmpty()) {
          content = "ℹ️ Actualmente no hay ningún pedido que coincida con los "
                    "criterios de búsqueda.";
        } else {
          QString md;
          if (!pend.isEmpty()) {
            md += QString("### 📦 Pedidos Sin Aceptar / Pendientes (%1):\n\n")
                      .arg(pend.size());
            for (const QJsonValue &pv : pend) {
              QJsonObject p = pv.toObject();
              md += QString("- **Pedido:** `%1` | **Proveedor:** %2 | "
                            "**Tienda:** %3 | **Fecha:** %4 | **Total:** %5\n")
                        .arg(p.value("numero_pedido").toString(),
                             p.value("proveedor").toString(),
                             p.value("tienda").toString(),
                             p.value("fecha").toString(),
                             p.value("total_pedido").toString());

              QJsonArray arts = p.value("articulos").toArray();
              if (!arts.isEmpty()) {
                md += "\n| Código | Producto | Unidades | Bonif. | Coste | "
                      "Total Base | PVP |\n";
                md +=
                    "| :--- | :--- | :---: | :---: | :---: | :---: | :---: |\n";
                for (const QJsonValue &av : arts) {
                  QJsonObject a = av.toObject();
                  md += QString("| `%1` | %2 | %3 | %4 | %5 | %6 | %7 |\n")
                            .arg(a.value("codigo").toString(),
                                 a.value("producto").toString())
                            .arg(a.value("unidades").toDouble())
                            .arg(a.value("bonificacion").toDouble(0.0))
                            .arg(a.value("precio_coste").toString())
                            .arg(a.value("base_imponible").toString())
                            .arg(a.value("pvp").toString());
                }
                md += "\n";
              }
            }
          }
          if (!acep.isEmpty()) {
            md += QString("### 📋 Pedidos Aceptados / Históricos (%1):\n\n")
                      .arg(acep.size());
            for (const QJsonValue &pv : acep) {
              QJsonObject p = pv.toObject();
              md += QString("- **Pedido:** `%1` | **Proveedor:** %2 | "
                            "**Tienda:** %3 | **Fecha:** %4 | **Total:** %5\n")
                        .arg(p.value("numero_pedido").toString(),
                             p.value("proveedor").toString(),
                             p.value("tienda").toString(),
                             p.value("fecha").toString(),
                             p.value("total_pedido").toString());

              QJsonArray arts = p.value("articulos").toArray();
              if (!arts.isEmpty()) {
                md += "\n| Código | Producto | Unidades | Coste | Total Base | "
                      "PVP |\n";
                md +=
                    "| :--- | :--- | :---: | :---: | :---: | :---: | :---: |\n";
                for (const QJsonValue &av : arts) {
                  QJsonObject a = av.toObject();
                  md += QString("| `%1` | %2 | %3 | %4 | %5 | %6 |\n")
                            .arg(a.value("codigo").toString(),
                                 a.value("producto").toString())
                            .arg(a.value("unidades").toDouble())
                            .arg(a.value("precio_coste").toString())
                            .arg(a.value("base_imponible").toString())
                            .arg(a.value("pvp").toString());
                }
                md += "\n";
              }
            }
          }
          content = md.trimmed();
        }
        break;
      } else if (tipo == "salidas_traspasos_tiendas") {
        QJsonArray salidasPend =
            resTool.value("salidas_en_preparacion_pendientes").toArray();
        if (!salidasPend.isEmpty()) {
          QString md =
              "### 🚚 Traspasos / Salidas en Preparación (Pendientes):\n\n";
          md += "| ID | Origen | Destino | Código | Producto | Cantidad | "
                "Caducidad | PVP |\n";
          md +=
              "| :--- | :--- | :--- | :--- | :--- | :---: | :---: | :---: |\n";
          for (const QJsonValue &sv : salidasPend) {
            QJsonObject s = sv.toObject();
            md += QString("| %1 | %2 | %3 | `%4` | %5 | %6 | %7 | %8 |\n")
                      .arg(s.value("id").toInt())
                      .arg(s.value("tienda_origen").toString())
                      .arg(s.value("tienda_destino").toString())
                      .arg(s.value("codigo").toString())
                      .arg(s.value("producto").toString())
                      .arg(s.value("cantidad").toInt())
                      .arg(s.value("fecha_caducidad").toString())
                      .arg(s.value("pvp").toString());
          }
          content = md.trimmed();
        }
        break;
      } else if (tipo == "ranking_productos_mas_vendidos" ||
                 resTool.contains("ranking")) {
        QJsonArray rk = resTool.value("ranking").toArray();
        if (!rk.isEmpty()) {
          QString md =
              QString("### 🔝 Top Productos Más Vendidos (%1 al %2):\n\n")
                  .arg(resTool.value("fecha_inicio").toString(),
                       resTool.value("fecha_fin").toString());
          md += "| # | Código | Producto | Marca | Familia | Unidades | "
                "Facturado |\n";
          md += "| :---: | :--- | :--- | :--- | :--- | :---: | :---: |\n";
          for (const QJsonValue &rv : rk) {
            QJsonObject r = rv.toObject();
            md += QString("| %1 | `%2` | %3 | %4 | %5 | %6 | %7 |\n")
                      .arg(r.value("posicion").toInt())
                      .arg(r.value("codigo").toString())
                      .arg(r.value("producto").toString().isEmpty()
                               ? r.value("nombre").toString()
                               : r.value("producto").toString())
                      .arg(r.value("fabricante").toString())
                      .arg(r.value("familia").toString())
                      .arg(r.value("unidades_vendidas").toDouble())
                      .arg(r.value("total_facturado").toString());
          }
          content = md.trimmed();
        }
        break;
      } else if (resTool.contains("resultados") &&
                 resTool.contains("sql_ejecutado")) {
        QJsonArray filas = resTool.value("resultados").toArray();
        if (!filas.isEmpty()) {
          QJsonObject f1 = filas.first().toObject();
          QStringList keys = f1.keys();
          QString md = "### 📊 Resultados de la Consulta:\n\n| ";
          for (const QString &k : keys)
            md += k + " | ";
          md += "\n| ";
          for (int k = 0; k < keys.size(); ++k)
            md += "--- | ";
          md += "\n";
          for (const QJsonValue &fv : filas) {
            QJsonObject fo = fv.toObject();
            md += "| ";
            for (const QString &k : keys) {
              md += fo.value(k).toVariant().toString() + " | ";
            }
            md += "\n";
          }
          content = md.trimmed();
        }
        break;
      } else if (resTool.contains("total_facturado") &&
                 (resTool.contains("desglose_por_tienda") ||
                  resTool.contains("total_efectivo"))) {
        // Síntesis directa de emergencia para resumen_ventas (evita respuestas
        // vacías o "Consulta completada.")
        QString fIni = resTool.value("fecha_inicio").toString();
        QString fFin = resTool.value("fecha_fin").toString();
        QString rango =
            (fIni == fFin) ? fIni : QString("%1 al %2").arg(fIni, fFin);
        QString md = QString("### 💰 Resumen de Ventas (%1):\n\n").arg(rango);
        md += QString("- **Total facturado:** %1\n")
                  .arg(resTool.value("total_facturado").toString());
        md += QString("- **Efectivo:** %1\n")
                  .arg(resTool.value("total_efectivo").toString());
        md += QString("- **Tarjeta:** %1\n")
                  .arg(resTool.value("total_tarjeta").toString());
        md += QString("- **Tickets:** %1 | **Unidades vendidas:** %2\n\n")
                  .arg(resTool.value("total_tickets").toInt())
                  .arg(resTool.value("total_unidades_vendidas").toDouble());

        QJsonArray desTiendas = resTool.value("desglose_por_tienda").toArray();
        if (!desTiendas.isEmpty()) {
          md += "#### Desglose por Tienda:\n";
          md += "| Tienda | Tickets | Unidades | Efectivo | Tarjeta | Total "
                "Ventas |\n";
          md += "| :--- | :---: | :---: | :---: | :---: | :---: |\n";
          for (const QJsonValue &tv : desTiendas) {
            QJsonObject t = tv.toObject();
            md += QString("| **%1** | %2 | %3 | %4 | %5 | %6 |\n")
                      .arg(t.value("tienda").toString())
                      .arg(t.value("numero_tickets").toInt())
                      .arg(t.value("unidades_vendidas").toDouble())
                      .arg(t.value("total_efectivo").toString())
                      .arg(t.value("total_tarjeta").toString())
                      .arg(t.value("total_ventas").toString());
          }
          md += "\n";
        }

        QJsonArray topP = resTool.value("top_productos_vendidos").toArray();
        if (!topP.isEmpty()) {
          md += "#### Top Productos Vendidos:\n";
          md += "| # | Producto | Unidades | Total |\n";
          md += "| :---: | :--- | :---: | :---: |\n";
          int maxP = qMin(topP.size(), 10);
          for (int pIdx = 0; pIdx < maxP; ++pIdx) {
            QJsonObject p = topP[pIdx].toObject();
            QString nomProd = p.value("producto").toString();
            QString codProd = p.value("codigo").toString().trimmed();
            QString prodTexto =
                codProd.isEmpty()
                    ? nomProd
                    : QString("[%1](articulo://%2)").arg(nomProd, codProd);
            md += QString("| %1 | %2 | %3 | %4 |\n")
                      .arg(p.value("posicion").toInt())
                      .arg(prodTexto)
                      .arg(p.value("unidades_vendidas").toDouble())
                      .arg(p.value("total_facturado").toString());
          }
        }
        content = md.trimmed();
        break;
      } else if (resTool.contains("periodo_actual") &&
                 resTool.contains("desglose_por_tienda") &&
                 resTool.contains("total_global_actual")) {
        // Síntesis directa para comparativa_ventas
        QString md =
            QString("### 📈 Comparativa de Ventas (%1 vs %2):\n\n")
                .arg(resTool.value("periodo_actual").toString(),
                     resTool.value("periodo_anterior_homologo").toString());
        md += QString("- **Periodo Actual:** %1 (%2 tickets)\n")
                  .arg(resTool.value("total_global_actual").toString())
                  .arg(resTool.value("tickets_global_actual").toInt());
        md += QString("- **Periodo Anterior:** %1 (%2 tickets)\n")
                  .arg(resTool.value("total_global_anterior").toString())
                  .arg(resTool.value("tickets_global_anterior").toInt());
        md += QString("- **Variación Global:** %1 (%2) - **%3**\n\n")
                  .arg(resTool.value("diferencia_global_euros").toString())
                  .arg(resTool.value("porcentaje_variacion_global").toString())
                  .arg(resTool.value("tendencia_global").toString());

        QJsonArray desTiendas = resTool.value("desglose_por_tienda").toArray();
        if (!desTiendas.isEmpty()) {
          md += "| Tienda | Actual | Anterior | Diferencia | Variación | "
                "Tendencia |\n";
          md += "| :--- | :---: | :---: | :---: | :---: | :---: |\n";
          for (const QJsonValue &tv : desTiendas) {
            QJsonObject t = tv.toObject();
            md +=
                QString("| **%1** | %2 | %3 | %4 | %5 | %6 |\n")
                    .arg(t.value("tienda").toString())
                    .arg(t.value("ventas_periodo_actual").toString())
                    .arg(t.value("ventas_periodo_anterior_homologo").toString())
                    .arg(t.value("diferencia_euros").toString())
                    .arg(t.value("porcentaje_variacion").toString())
                    .arg(t.value("tendencia").toString());
          }
        }
        content = md.trimmed();
        break;
      } else if (resTool.contains("articulos") &&
                 (resTool.contains("total_coincidencias") ||
                  resTool.contains("termino_buscado"))) {
        // Síntesis directa para consultar_stock
        QJsonArray arts = resTool.value("articulos").toArray();
        QString term = resTool.value("termino_buscado").toString();
        if (term.isEmpty())
          term = resTool.value("termino").toString();
        QString tSol = resTool.value("tienda_solicitada").toString();
        if (tSol.isEmpty())
          tSol = resTool.value("tienda").toString();

        if (arts.isEmpty()) {
          if (!tSol.isEmpty() && tSol.toLower() != "todas" &&
              tSol.toLower() != "all") {
            content = QString("ℹ️ No se encontraron artículos que coincidan con "
                              "'%1' en la tienda **%2** ni en el catálogo.")
                          .arg(term.isEmpty() ? "la búsqueda" : term, tSol);
          } else if (!term.isEmpty()) {
            content = QString("ℹ️ No se encontraron artículos que coincidan con "
                              "la búsqueda '%1' en el catálogo.")
                          .arg(term);
          } else {
            content = "ℹ️ No se encontraron artículos que coincidan con los "
                      "criterios solicitados.";
          }
        } else {
          QString md =
              QString("### 📦 Artículos Encontrados (%1 resultados):\n\n")
                  .arg(resTool.value("total_coincidencias").toInt(arts.size()));
          md += "| Código | Producto | Marca | Familia | Stock | PVP |\n";
          md += "| :--- | :--- | :--- | :--- | :---: | :---: |\n";
          for (const QJsonValue &av : arts) {
            QJsonObject a = av.toObject();
            md += QString("| `%1` | %2 | %3 | %4 | %5 | %6 |\n")
                      .arg(a.value("codigo").toString(),
                           a.value("nombre").toString(),
                           a.value("fabricante").toString(),
                           a.value("familia").toString(),
                           QString::number(a.value("stock_total").toDouble(),
                                           'f', 1),
                           a.value("pvp").toString());
          }
          content = md.trimmed();
        }
        break;
      }
    }
  }

  // Calcular tiempo de respuesta y guardar en el log de peticiones
  int tiempoMs =
      (m_tiempoInicioMs > 0)
          ? (int)(QDateTime::currentMSecsSinceEpoch() - m_tiempoInicioMs)
          : 0;
  int idTienda = conf ? conf->getIdTienda() : 1;
  QString usuario = conf ? conf->getUsuario() : "Ladis";
  QString textoFinal = content.trimmed();

  // Corregir y enriquecer enlaces interactivos de artículos basándonos en los
  // datos reales de las herramientas ejecutadas
  textoFinal = corregirYEnriquecerEnlacesArticulos(textoFinal, m_historial);

  if (textoFinal.isEmpty() || (m_herramientasUsadasPeticion.isEmpty() &&
                               esRespuestaEvasiva(textoFinal))) {
    if (!m_herramientasUsadasPeticion.isEmpty()) {
      textoFinal = "Consulta completada con éxito.";
    } else {
      textoFinal =
          QString("No he podido procesar con claridad la petición '%1'. "
                  "¿Podrías indicarme qué necesitas consultar (por ejemplo "
                  "ventas, productos más vendidos, stock o pedidos)?")
              .arg(m_peticionActual);
    }
  }

  m_ultimoLogId = guardarLogPeticion(m_peticionActual, textoFinal,
                                     m_herramientasUsadasPeticion, tiempoMs,
                                     idTienda, usuario, m_modelo, 0);

  m_procesando = false;
  m_profundidadToolCalls = 0;
  emit estadoCambiado("Listo");
  emit respuestaRecibida(textoFinal, m_ultimoLogId);
}

/**
 * @brief Comprueba si el rol de usuario activo tiene permiso para ejecutar una
 * herramienta concreta.
 *
 * Mapeo exhaustivo según la matriz de permisos por tool:
 * - Admin (rol 0) siempre tiene acceso total.
 * - Sin sesión activa (rol < 0) o sin conf -> denegado.
 *
 * @param nombreTool Nombre o alias de la herramienta solicitada
 * @return true si el usuario actual tiene autorización, false en caso
 * contrario.
 */
bool AsistenteIA::tienePermisoParaTool(const QString &nombreTool) const {
  if (!conf || !conf->permisos()) {
    return false;
  }

  // Sin sesión de usuario activa
  if (conf->getRol() < 0) {
    return false;
  }

  // El rol 0 (Administrador) siempre tiene permiso para todo
  if (conf->getRol() == 0) {
    return true;
  }

  // 1. Consulta SQL directa: estrictamente reservada a Administrador
  if (nombreTool == "ejecutar_consulta_sql") {
    return false;
  }

  // 2. Artículos y Stock
  if (nombreTool == "consultar_stock" ||
      nombreTool == "buscar_por_indicacion") {
    return conf->permisos()->tiene("articulos") ||
           conf->permisos()->tiene("ventas");
  }
  if (nombreTool == "articulos_bajo_minimo" ||
      nombreTool == "prevision_cobertura_stock" ||
      nombreTool == "comparativa_stock_tiendas" ||
      nombreTool == "rebalanceo_stock" || nombreTool == "comparativa_stock" ||
      nombreTool == "stock_intertiendas" ||
      nombreTool == "distribucion_stock") {
    return conf->permisos()->tiene("articulos");
  }

  // 3. Caducidades
  if (nombreTool == "consultar_caducidades" ||
      nombreTool == "consultar_caducidades_lotes") {
    return conf->permisos()->tiene("caducidades") ||
           conf->permisos()->tiene("articulos");
  }

  // 4. Clientes y PII protegida (GDPR / LOPD)
  if (nombreTool == "buscar_clientes" ||
      nombreTool == "ultimas_compras_cliente" ||
      nombreTool == "consultar_vales_clientes" ||
      nombreTool == "vales_pendientes" || nombreTool == "consultar_vales" ||
      nombreTool == "saldos_clientes" || nombreTool == "vales_clientes") {
    return conf->permisos()->tiene("clientes");
  }
  if (nombreTool == "consultar_encargos_clientes" ||
      nombreTool == "consultar_encargos" ||
      nombreTool == "encargos_clientes" ||
      nombreTool == "encargos_pendientes") {
    return conf->permisos()->tiene("clientes") ||
           conf->permisos()->tiene("encargos");
  }

  // 5. Estadísticas y Métricas de Facturación
  if (nombreTool == "resumen_ventas" || nombreTool == "ventas_periodo" ||
      nombreTool == "ventas_filtradas" || nombreTool == "consultar_ventas" ||
      nombreTool == "ventas_fechas" || nombreTool == "ventas_dia" ||
      nombreTool == "productos_mas_vendidos" ||
      nombreTool == "facturacion_por_horas" ||
      nombreTool == "horas_mas_ventas" || nombreTool == "horas_pico_ventas") {
    return conf->permisos()->tiene("estadisticas") ||
           conf->permisos()->tiene("listado_ventas");
  }
  if (nombreTool == "comparativa_ventas" ||
      nombreTool == "ventas_por_usuario" || nombreTool == "ventas_usuario" ||
      nombreTool == "ventas_empleado" || nombreTool == "ranking_vendedores" ||
      nombreTool == "ranking_usuarios" || nombreTool == "ventas_empleados") {
    return conf->permisos()->tiene("estadisticas");
  }

  // 6. Cajas y Arqueos
  if (nombreTool == "ultimos_arqueos" ||
      nombreTool == "auditoria_descuadres_caja" ||
      nombreTool == "descuadres_caja" || nombreTool == "auditoria_arqueos" ||
      nombreTool == "descuadres_arqueos" || nombreTool == "arqueos_descuadre") {
    return conf->permisos()->tiene("cajas.ver_arqueos") ||
           conf->permisos()->tiene("listado_arqueos");
  }
  if (nombreTool == "consultar_movimientos_caja" ||
      nombreTool == "movimientos_caja" ||
      nombreTool == "entradas_salidas_caja" || nombreTool == "gastos_caja" ||
      nombreTool == "caja_chica") {
    return conf->permisos()->tiene("cajas.entradas_salidas") ||
           conf->permisos()->tiene("cajas");
  }

  // 7. Proveedores y Compras
  if (nombreTool == "consultar_compras_proveedor" ||
      nombreTool == "proveedores_producto" ||
      nombreTool == "historial_compras_proveedor") {
    return conf->permisos()->tiene("proveedores");
  }
  if (nombreTool == "buscar_facturas_compra_articulo" ||
      nombreTool == "facturas_compra" || nombreTool == "buscar_facturas" ||
      nombreTool == "lineas_factura_compra" ||
      nombreTool == "compras_articulo" ||
      nombreTool == "buscar_albaranes_compra" ||
      nombreTool == "consultar_facturas_proveedores" ||
      nombreTool == "consultar_facturas" ||
      nombreTool == "facturas_pendientes" ||
      nombreTool == "vencimientos_facturas" ||
      nombreTool == "consultar_vencimientos") {
    return conf->permisos()->tiene("proveedores") ||
           conf->permisos()->tiene("facturas");
  }
  if (nombreTool == "resumen_compras_proveedores" ||
      nombreTool == "compras_proveedores" ||
      nombreTool == "estadisticas_compras" ||
      nombreTool == "gastos_proveedores" ||
      nombreTool == "total_compras_proveedor") {
    return conf->permisos()->tiene("proveedores") ||
           conf->permisos()->tiene("estadisticas");
  }

  // 8. Logística: Traspasos, Salidas y Pedidos
  if (nombreTool == "consultar_salidas_tiendas" ||
      nombreTool == "consultar_salidas" || nombreTool == "salidas_tiendas" ||
      nombreTool == "traspasos_tiendas" || nombreTool == "genero_salidas" ||
      nombreTool == "consultar_traspasos_intertiendas" ||
      nombreTool == "traspasos_intertiendas" ||
      nombreTool == "traspasos_entre_tiendas" ||
      nombreTool == "envios_tiendas" || nombreTool == "recepcion_traspasos") {
    return conf->permisos()->tiene("movimientos") ||
           conf->permisos()->tiene("salidas");
  }
  if (nombreTool == "consultar_pedidos" || nombreTool == "pedidos_proveedor" ||
      nombreTool == "pedidos_pendientes" || nombreTool == "pedidos_aceptados" ||
      nombreTool == "detalle_pedido" || nombreTool == "consultar_pedido") {
    return conf->permisos()->tiene("gestionar_pedidos");
  }

  // 9. Usuarios del Sistema y Actividad Laboral
  if (nombreTool == "consultar_usuarios" || nombreTool == "listar_usuarios" ||
      nombreTool == "empleados" || nombreTool == "vendedores" ||
      nombreTool == "cajeros") {
    return conf->permisos()->tiene("usuarios");
  }
  if (nombreTool == "actividad_usuario" || nombreTool == "tickets_usuario" ||
      nombreTool == "productos_usuario" ||
      nombreTool == "ultimos_tickets_usuario") {
    return conf->permisos()->tiene("estadisticas") ||
           conf->permisos()->tiene("usuarios");
  }

  // Cualquier herramienta no explícitamente autorizada se deniega por defecto
  return false;
}

/**
 * @brief Despacha la ejecución de herramientas a los métodos correspondientes
 * tras verificar permisos.
 */
QJsonObject AsistenteIA::ejecutarHerramienta(const QString &nombre,
                                             const QJsonObject &argumentos) {
  // Verificación de seguridad defensiva: comprobar permisos del usuario activo
  if (!tienePermisoParaTool(nombre)) {
    QJsonObject err;
    err["error"] = QString("Permiso denegado: El usuario activo no tiene "
                           "autorización para ejecutar la herramienta '%1'.")
                       .arg(nombre);
    return err;
  }

  if (nombre == "consultar_stock") {
    return toolConsultarStock(argumentos);
  } else if (nombre == "articulos_bajo_minimo") {
    return toolArticulosBajoMinimo(argumentos);
  } else if (nombre == "resumen_ventas" || nombre == "ventas_periodo" ||
             nombre == "ventas_filtradas" || nombre == "consultar_ventas" ||
             nombre == "ventas_fechas" || nombre == "ventas_dia") {
    return toolResumenVentas(argumentos);
  } else if (nombre == "ultimos_arqueos") {
    return toolUltimosArqueos(argumentos);
  } else if (nombre == "buscar_clientes") {
    return toolBuscarClientes(argumentos);
  } else if (nombre == "ultimas_compras_cliente") {
    return toolUltimasComprasCliente(argumentos);
  } else if (nombre == "buscar_por_indicacion") {
    return toolBuscarPorSintoma(argumentos);
  } else if (nombre == "productos_mas_vendidos") {
    return toolProductosMasVendidos(argumentos);
  } else if (nombre == "comparativa_ventas") {
    return toolComparativaVentas(argumentos);
  } else if (nombre == "prevision_cobertura_stock") {
    return toolPrevisionCoberturaStock(argumentos);
  } else if (nombre == "consultar_caducidades" ||
             nombre == "consultar_caducidades_lotes") {
    return toolConsultarCaducidades(argumentos);
  } else if (nombre == "consultar_compras_proveedor" ||
             nombre == "proveedores_producto" ||
             nombre == "historial_compras_proveedor") {
    return toolConsultarComprasProveedor(argumentos);
  } else if (nombre == "facturacion_por_horas" ||
             nombre == "horas_mas_ventas" || nombre == "horas_pico_ventas") {
    return toolFacturacionPorHoras(argumentos);
  } else if (nombre == "consultar_salidas_tiendas" ||
             nombre == "consultar_salidas" || nombre == "salidas_tiendas" ||
             nombre == "traspasos_tiendas" || nombre == "genero_salidas") {
    return toolConsultarSalidasTiendas(argumentos);
  } else if (nombre == "consultar_pedidos" || nombre == "pedidos_proveedor" ||
             nombre == "pedidos_pendientes" || nombre == "pedidos_aceptados" ||
             nombre == "detalle_pedido" || nombre == "consultar_pedido") {
    return toolConsultarPedidos(argumentos);
  } else if (nombre == "consultar_usuarios" || nombre == "listar_usuarios" ||
             nombre == "empleados" || nombre == "vendedores" ||
             nombre == "cajeros") {
    return toolConsultarUsuarios(argumentos);
  } else if (nombre == "ventas_por_usuario" || nombre == "ventas_usuario" ||
             nombre == "ventas_empleado" || nombre == "ranking_vendedores" ||
             nombre == "ranking_usuarios" || nombre == "ventas_empleados") {
    return toolVentasPorUsuario(argumentos);
  } else if (nombre == "actividad_usuario" || nombre == "tickets_usuario" ||
             nombre == "productos_usuario" ||
             nombre == "ultimos_tickets_usuario") {
    return toolActividadUsuario(argumentos);
  } else if (nombre == "consultar_movimientos_caja" ||
             nombre == "movimientos_caja" ||
             nombre == "entradas_salidas_caja" || nombre == "gastos_caja" ||
             nombre == "caja_chica") {
    return toolConsultarMovimientosCaja(argumentos);
  } else if (nombre == "comparativa_stock_tiendas" ||
             nombre == "rebalanceo_stock" || nombre == "comparativa_stock" ||
             nombre == "stock_intertiendas" || nombre == "distribucion_stock") {
    return toolComparativaStockTiendas(argumentos);
  } else if (nombre == "auditoria_descuadres_caja" ||
             nombre == "descuadres_caja" || nombre == "auditoria_arqueos" ||
             nombre == "descuadres_arqueos" || nombre == "arqueos_descuadre") {
    return toolAuditoriaDescuadresCaja(argumentos);
  } else if (nombre == "resumen_compras_proveedores" ||
             nombre == "compras_proveedores" ||
             nombre == "estadisticas_compras" ||
             nombre == "gastos_proveedores" ||
             nombre == "total_compras_proveedor") {
    return toolResumenComprasProveedores(argumentos);
  } else if (nombre == "consultar_traspasos_intertiendas" ||
             nombre == "traspasos_intertiendas" ||
             nombre == "traspasos_entre_tiendas" ||
             nombre == "envios_tiendas" || nombre == "recepcion_traspasos") {
    return toolConsultarTraspasosIntertiendas(argumentos);
  } else if (nombre == "buscar_facturas_compra_articulo" ||
             nombre == "facturas_compra" || nombre == "buscar_facturas" ||
             nombre == "lineas_factura_compra" ||
             nombre == "compras_articulo" ||
             nombre == "buscar_albaranes_compra") {
    return toolBuscarFacturasCompraArticulo(argumentos);
  } else if (nombre == "consultar_vales_clientes" ||
             nombre == "vales_pendientes" || nombre == "consultar_vales" ||
             nombre == "saldos_clientes" || nombre == "vales_clientes") {
    return toolConsultarValesClientes(argumentos);
  } else if (nombre == "consultar_encargos_clientes" ||
             nombre == "consultar_encargos" ||
             nombre == "encargos_clientes" ||
             nombre == "encargos_pendientes") {
    return toolConsultarEncargosClientes(argumentos);
  } else if (nombre == "consultar_facturas_proveedores" ||
             nombre == "consultar_facturas" ||
             nombre == "facturas_pendientes" ||
             nombre == "vencimientos_facturas" ||
             nombre == "consultar_vencimientos") {
    return toolConsultarFacturasProveedores(argumentos);
  } else if (nombre == "ejecutar_consulta_sql") {
    return toolEjecutarConsultaSql(argumentos);
  }

  QJsonObject err;
  err["error"] = QString("Herramienta desconocida: %1").arg(nombre);
  return err;
}

// ─────────────────────────────────────────────────────────────────────────────
// Implementación de Herramientas de Negocio (Tools con soporte Multi-Tienda)
// ─────────────────────────────────────────────────────────────────────────────

/**
 * @brief Limpia etiquetas HTML y recorta el texto a una longitud máxima para no
 * saturar a la IA pero incluir composición e ingredientes.
 */
static QString limpiarTextoHtml(const QString &html, int maxLongitud = 450) {
  if (html.isEmpty())
    return "";
  QString txt = html;
  txt.remove(QRegularExpression(
      "<style.*?</style>", QRegularExpression::DotMatchesEverythingOption));
  txt.remove(QRegularExpression(
      "<script.*?</script>", QRegularExpression::DotMatchesEverythingOption));
  txt.remove(QRegularExpression("<[^>]*>"));
  txt = txt.simplified();
  if (txt.length() > maxLongitud) {
    txt = txt.left(maxLongitud) + "...";
  }
  return txt;
}

/**
 * @brief Resuelve las conexiones de bases de datos a consultar según el
 * parámetro 'tienda'.
 */
static QStringList resolverConexiones(const QString &tiendaFiltro) {
  QStringList conexiones;
  QString t = tiendaFiltro.trimmed().toLower();

  QStringList activas =
      conf ? conf->getNombreConexionesActivas() : QStringList();
  QString localConn = conf ? conf->getConexionLocal() : "DB";
  if (localConn.isEmpty())
    localConn = "DB";

  if (t.isEmpty() || t == "local" || t == "esta" || t == "actual") {
    conexiones.append(localConn);
  } else if (t.contains("toda") || t.contains("all")) {
    conexiones.append(localConn);
    for (const QString &c : activas) {
      if (c != localConn && !conexiones.contains(c)) {
        // Solo incluir tiendas remotas cuya conexión esté actualmente abierta
        if (QSqlDatabase::contains(c) && QSqlDatabase::database(c).isOpen()) {
          conexiones.append(c);
        }
      }
    }
  } else {
    // Buscar coincidencia en las conexiones remotas activas o local
    bool encontrada = false;
    if (localConn.toLower().contains(t)) {
      conexiones.append(localConn);
      encontrada = true;
    }
    for (const QString &c : activas) {
      if (c.toLower().contains(t)) {
        if (QSqlDatabase::contains(c) && QSqlDatabase::database(c).isOpen()) {
          if (!conexiones.contains(c))
            conexiones.append(c);
          encontrada = true;
        }
      }
    }
    if (!encontrada) {
      if (QSqlDatabase::contains(tiendaFiltro) &&
          QSqlDatabase::database(tiendaFiltro).isOpen()) {
        conexiones.append(tiendaFiltro);
      } else {
        conexiones.append(localConn);
      }
    }
  }

  return conexiones;
}

struct AreaSaludNatural {
  int id = 0;
  QString categoria;
  QStringList detonantes;
  QStringList terminosClave;
};

static QList<AreaSaludNatural> g_cacheConocimiento;
static std::atomic<bool> g_conocimientoCargado{false};

/**
 * @brief Obtiene la base de conocimiento activa desde la base de datos (con
 * caché y fallback).
 */
static QList<AreaSaludNatural> obtenerConocimientoFitoterapia() {
  if (g_conocimientoCargado.load() && !g_cacheConocimiento.isEmpty()) {
    return g_cacheConocimiento;
  }

  g_cacheConocimiento.clear();

  QSqlDatabase db = QSqlDatabase::database();
  if (QSqlDatabase::contains(SyncManager::CONEXION_NUBE) &&
      QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen()) {
    db = QSqlDatabase::database(SyncManager::CONEXION_NUBE);
  } else {
    QString connLocal = conf ? conf->getConexionLocal() : "DB";
    if (connLocal.isEmpty())
      connLocal = "DB";
    if (QSqlDatabase::contains(connLocal)) {
      db = QSqlDatabase::database(connLocal);
    }
  }

  if (db.isOpen()) {
    QSqlQuery q(db);
    if (q.exec("SELECT id, categoria, detonantes, terminos_clave FROM "
               "ia_conocimiento WHERE activo = 1 ORDER BY id ASC")) {
      while (q.next()) {
        AreaSaludNatural a;
        a.id = q.value("id").toInt();
        a.categoria = q.value("categoria").toString();

        QString detStr = q.value("detonantes").toString();
        for (const QString &d : detStr.split(",", Qt::SkipEmptyParts)) {
          QString limpio = d.trimmed().toLower();
          if (!limpio.isEmpty())
            a.detonantes.append(limpio);
        }

        QString termStr = q.value("terminos_clave").toString();
        for (const QString &t : termStr.split(",", Qt::SkipEmptyParts)) {
          QString limpio = t.trimmed().toLower();
          if (!limpio.isEmpty())
            a.terminosClave.append(limpio);
        }

        if (!a.detonantes.isEmpty() && !a.terminosClave.isEmpty()) {
          g_cacheConocimiento.append(a);
        }
      }
    }
  }

  // Fallback con valores predeterminados de fitoterapia si la BD está vacía
  if (g_cacheConocimiento.isEmpty()) {
    struct DefaultEntry {
      const char *cat;
      const char *det;
      const char *term;
    };
    static const DefaultEntry DEFAULTS[] = {
        {"Articulaciones",
         "articul, hueso, dolor, rodilla, espalda, lumbar, artrosis, artritis, "
         "cartilag, reuma, tendon, bursitis, tendinitis, fascitis, ciatica, "
         "esguince",
         "colamag, curcurina, artripol, cannalges, colagen, curcuma, "
         "harpagofit, harpagofito, glucosamin, msm, condroitina, membrana, "
         "silici, magnesi"},
        {"Colesterol",
         "colesterol, triglicerid, lipido, cardio, corazon, arterial, tension",
         "colestia, lecidol, ometrix, nivelcol, cardiepa, monacolina, "
         "levadura, arroz rojo, bergamota, omega, fitosterol, ajo negro, "
         "berberina"},
        {"Digestión",
         "digest, pesadez, gas, vientre, hinchazon, higado, hepatic, vesicula, "
         "reflujo, ardor, acidez, estomago, transito, estrenimient",
         "carbomag, despatic, drenadiet, alivia tus gases, como un reloj, "
         "vientre plano, alcachofa, cardo mariano, silimarina, desmodium, "
         "boldo, hinojo, probiotico, carbon vegetal, plantago"},
        {"Inmunidad / Garganta",
         "resfriad, gripe, tos, garganta, mucus, mucosidad, congestion, "
         "defensa, inmune, inmunidad, catarro, afon",
         "propol, echinacea, equinacea, tomillo, drosera, malvavisco, "
         "eucalipt, llanten, vitamina c, reishi, inmuno, bronpul"},
        {"Sueño / Nervios",
         "dormir, insomni, sueno, nervio, ansiedad, estres, relaj, depres, "
         "animo",
         "sedaner, nervaplant, melatonina, valeriana, pasiflora, amapola, "
         "ashwagandha, triptofano, gaba, melisa, hiperico"},
        {"Circulación",
         "circulac, piernas cansadas, pesadez piernas, varices, hemorroid, "
         "retencion, celulit",
         "circular, flebodiet, ginkgo, castaño de indias, vid roja, rusco, "
         "hamamelis, centella, cola caballo, drenadiet"},
        {"Vías Urinarias",
         "cistitis, orina, urinari, prostata, infeccion orina, arandano",
         "arandano rojo, cranberry, d-manosa, gayuba, sabal, epilobio, "
         "calabaza"},
        {"Control de Peso",
         "adelgazar, peso, grasa, quemagrasa, sacian, dieta, retencion "
         "liquidos",
         "drenadiet, controla tu peso, carnitina, glucomanano, garcinia, te "
         "verde, fucus, chitosan"},
        {"Memoria / Energía",
         "memoria, estudio, concentrac, cansanci, fatiga, agotamient, energia, "
         "vitalidad",
         "aktiner, jalea, ginseng, eleuterococo, bacopa, fosfatidilserina, "
         "coenzima q10, guarana, maca"},
        {"Menopausia", "menopaus, sofocos, regla, menstrua, ciclo, hormon",
         "isoflavonas, cimicifuga, onagra, salvia, sauzgatillo, probidiet "
         "intimo"}};
    for (const auto &d : DEFAULTS) {
      AreaSaludNatural a;
      a.categoria = QString::fromUtf8(d.cat);
      for (const QString &det :
           QString::fromUtf8(d.det).split(",", Qt::SkipEmptyParts))
        a.detonantes.append(det.trimmed().toLower());
      for (const QString &term :
           QString::fromUtf8(d.term).split(",", Qt::SkipEmptyParts))
        a.terminosClave.append(term.trimmed().toLower());
      g_cacheConocimiento.append(a);
    }
  }

  g_conocimientoCargado.store(true);
  return g_cacheConocimiento;
}

void AsistenteIA::invalidarCacheConocimiento() {
  g_conocimientoCargado.store(false);
}

void AsistenteIA::recargarConocimiento() {
  g_conocimientoCargado.store(false);
  obtenerConocimientoFitoterapia();
  qDebug() << "AsistenteIA: Base de conocimiento recargada con"
           << g_cacheConocimiento.size() << "categorías activas.";
}

/**
 * @brief Consulta información detallada de stock y precios de artículos en una
 * o varias tiendas.
 */
QJsonObject AsistenteIA::toolConsultarStock(const QJsonObject &args) {
  QString termino = args.value("termino").toString().trimmed();
  if (termino.isEmpty())
    termino = args.value("producto").toString().trimmed();
  if (termino.isEmpty())
    termino = args.value("articulo").toString().trimmed();
  if (termino.isEmpty())
    termino = args.value("codigo").toString().trimmed();
  if (termino.isEmpty())
    termino = args.value("cod").toString().trimmed();
  if (termino.isEmpty())
    termino = args.value("item").toString().trimmed();
  if (termino.isEmpty())
    termino = args.value("description").toString().trimmed();
  if (termino.isEmpty())
    termino = args.value("query").toString().trimmed();
  if (termino.isEmpty())
    termino = args.value("search").toString().trimmed();
  if (termino.isEmpty())
    termino = args.value("nombre").toString().trimmed();
  if (termino.isEmpty())
    termino = args.value("text").toString().trimmed();

  QString familiaFiltro = args.value("familia").toString().trimmed();
  if (familiaFiltro.isEmpty())
    familiaFiltro = args.value("categoria").toString().trimmed();

  QString fabricanteFiltro = args.value("fabricante").toString().trimmed();
  if (fabricanteFiltro.isEmpty())
    fabricanteFiltro = args.value("marca").toString().trimmed();
  if (fabricanteFiltro.isEmpty())
    fabricanteFiltro = args.value("laboratorio").toString().trimmed();

  QString proveedorFiltro = args.value("proveedor").toString().trimmed();
  if (proveedorFiltro.isEmpty())
    proveedorFiltro = args.value("distribuidor").toString().trimmed();

  // Fallback universal: si la IA usa cualquier otra clave desconocida para el
  // nombre/producto
  if (termino.isEmpty()) {
    for (auto it = args.begin(); it != args.end(); ++it) {
      QString k = it.key().toLower();
      if (k != "tienda" && k != "store" && k != "familia" && k != "categoria" &&
          k != "fabricante" && k != "marca" && k != "laboratorio" &&
          k != "proveedor" && k != "distribuidor" && it.value().isString()) {
        QString val = it.value().toString().trimmed();
        if (!val.isEmpty()) {
          termino = val;
          break;
        }
      }
    }
  }

  // Fallback del historial si el término viene vacío o con palabras
  // conversacionales
  if (termino.isEmpty() || termino.contains("previst") ||
      termino.contains("rest") || termino.contains("suficiente") ||
      termino.contains("ano")) {
    for (int i = m_historial.size() - 1; i >= 0; --i) {
      QJsonObject msg = m_historial[i].toObject();
      if (msg.value("role").toString() == "tool") {
        QJsonDocument doc =
            QJsonDocument::fromJson(msg.value("content").toString().toUtf8());
        if (doc.isObject()) {
          QJsonObject tRes = doc.object();
          if (tRes.contains("articulos")) {
            QJsonArray arts = tRes.value("articulos").toArray();
            if (!arts.isEmpty()) {
              termino = arts[0].toObject().value("nombre").toString();
              break;
            }
          }
          if (tRes.contains("productos")) {
            QJsonArray prods = tRes.value("productos").toArray();
            if (!prods.isEmpty()) {
              termino = prods[0].toObject().value("nombre").toString();
              break;
            }
          }
        }
      }
    }
  }

  // Si el término tiene múltiples nombres unidos por " y ", tomar la parte
  // principal
  if (termino.contains(" y ")) {
    termino = termino.split(" y ")[0].trimmed();
  }

  QString tiendaFiltro = args.value("tienda").toString().trimmed();
  if (tiendaFiltro.isEmpty())
    tiendaFiltro = args.value("store").toString().trimmed();
  if (tiendaFiltro.isEmpty())
    tiendaFiltro = "todas";

  int idTiendaFiltro = resolverIdTiendaFiltro(tiendaFiltro);

  QJsonObject res;
  QJsonArray articulosArray;

  QString orden = args.value("orden").toString().trimmed().toLower();
  int limite = args.value("limite").toInt();
  if (limite <= 0)
    limite = 25;
  if (limite > 100)
    limite = 100;

  // Detectar automáticamente intenciones de ordenación por precio en el término
  QString terminoMinus = termino.toLower();
  if (terminoMinus.contains("mas caro") || terminoMinus.contains("más caro") ||
      terminoMinus.contains("mas caros") ||
      terminoMinus.contains("más caros") ||
      terminoMinus.contains("precio mas alto") ||
      terminoMinus.contains("precio más alto") ||
      terminoMinus.contains("precios mas altos") ||
      terminoMinus.contains("precios más altos") ||
      terminoMinus.contains("mas alto") || terminoMinus.contains("más alto") ||
      terminoMinus.contains("mas altos") ||
      terminoMinus.contains("más altos") ||
      terminoMinus.contains("mayor precio") ||
      terminoMinus.contains("mas costoso") ||
      terminoMinus.contains("más costoso") ||
      terminoMinus.contains("mas costosos") ||
      terminoMinus.contains("más costosos")) {
    if (orden.isEmpty())
      orden = "precio_desc";
    termino.remove(QRegularExpression(
        "m[aá]s\\s+caro[s]?", QRegularExpression::CaseInsensitiveOption));
    termino.remove(
        QRegularExpression("precio[s]?\\s+m[aá]s\\s+alto[s]?",
                           QRegularExpression::CaseInsensitiveOption));
    termino.remove(QRegularExpression(
        "m[aá]s\\s+alto[s]?", QRegularExpression::CaseInsensitiveOption));
    termino.remove(QRegularExpression(
        "mayor\\s+precio", QRegularExpression::CaseInsensitiveOption));
    termino.remove(QRegularExpression(
        "m[aá]s\\s+costoso[s]?", QRegularExpression::CaseInsensitiveOption));
    termino = termino.trimmed();
  } else if (terminoMinus.contains("mas barato") ||
             terminoMinus.contains("más barato") ||
             terminoMinus.contains("mas baratos") ||
             terminoMinus.contains("más baratos") ||
             terminoMinus.contains("precio mas bajo") ||
             terminoMinus.contains("precio más bajo") ||
             terminoMinus.contains("precios mas bajos") ||
             terminoMinus.contains("precios más bajos") ||
             terminoMinus.contains("mas bajo") ||
             terminoMinus.contains("más bajo") ||
             terminoMinus.contains("mas bajos") ||
             terminoMinus.contains("más bajos") ||
             terminoMinus.contains("menor precio") ||
             terminoMinus.contains("mas economico") ||
             terminoMinus.contains("más económico") ||
             terminoMinus.contains("mas economicos") ||
             terminoMinus.contains("más económicos")) {
    if (orden.isEmpty())
      orden = "precio_asc";
    termino.remove(QRegularExpression(
        "m[aá]s\\s+barato[s]?", QRegularExpression::CaseInsensitiveOption));
    termino.remove(
        QRegularExpression("precio[s]?\\s+m[aá]s\\s+bajo[s]?",
                           QRegularExpression::CaseInsensitiveOption));
    termino.remove(QRegularExpression(
        "m[aá]s\\s+bajo[s]?", QRegularExpression::CaseInsensitiveOption));
    termino.remove(QRegularExpression(
        "menor\\s+precio", QRegularExpression::CaseInsensitiveOption));
    termino.remove(
        QRegularExpression("m[aá]s\\s+econ[oó]mico[s]?",
                           QRegularExpression::CaseInsensitiveOption));
    termino = termino.trimmed();
  }

  // Extraer palabras clave (tokens) para permitir coincidencias intercaladas
  // Lista completa de stopWords en español para no filtrar por palabras
  // conversacionales o genéricas
  QStringList palabras;
  static const QStringList stopWords = {
      "de",          "del",         "la",           "el",
      "los",         "las",         "un",           "uno",
      "una",         "unos",        "unas",         "y",
      "en",          "con",         "por",          "para",
      "que",         "qué",         "al",           "sobre",
      "entre",       "hay",         "articulos",    "artículos",
      "articulo",    "artículo",    "productos",    "producto",
      "item",        "items",       "precio",       "precios",
      "pvp",         "coste",       "costes",       "costoso",
      "costosos",    "caro",        "caros",        "barato",
      "baratos",     "alto",        "altos",        "bajo",
      "bajos",       "economico",   "económico",    "economicos",
      "económicos",  "cual",        "cuál",         "cuales",
      "cuáles",      "es",          "son",          "cuanto",
      "cuánto",      "cuanta",      "cuánta",       "cuantos",
      "cuántos",     "cuantas",     "cuántas",      "busca",
      "buscar",      "buscame",     "búscame",      "dime",
      "dame",        "mostrar",     "ver",          "listar",
      "tener",       "tenemos",     "disponemos",   "existe",
      "existen",     "lleva",       "llevan",       "lleve",
      "lleven",      "contiene",    "contienen",    "contenga",
      "contengan",   "tienen",      "tiene",        "tenga",
      "tengan",      "ingrediente", "ingredientes", "composicion",
      "composición", "principio",   "principios",   "activo",
      "activos",     "marca",       "marcas",       "fabricante",
      "fabricantes", "laboratorio", "laboratorios", "tipo",
      "tipos",       "clase",       "clases",       "familia",
      "familias",    "stock",       "existencia",   "existencias",
      "disponible",  "disponibles"};

  if (!termino.isEmpty()) {
    for (const QString &w :
         termino.split(QRegularExpression("[\\s,;+]+"), Qt::SkipEmptyParts)) {
      QString wClean = w.trimmed();
      if (wClean.length() >= 2 && !stopWords.contains(wClean.toLower())) {
        palabras.append(wClean);
      }
    }
  }

  // Si no quedan palabras clave pero se especificó orden, familia, marca o
  // proveedor, es una consulta válida
  if (palabras.isEmpty() && termino.isEmpty() && familiaFiltro.isEmpty() &&
      fabricanteFiltro.isEmpty() && proveedorFiltro.isEmpty() &&
      orden.isEmpty()) {
    res["error"] = "Debe especificar al menos un término, familia, fabricante "
                   "o proveedor, o un criterio de ordenación (ej. precio_desc) "
                   "para consultar el catálogo o stock.";
    return res;
  }

  bool consultadoNube = false;
  int totalCoincidencias = 0;

  // 1. Priorizar NUBE si está disponible (consulta unificada de todas las
  // tiendas en stock_tiendas_nube)
  if (QSqlDatabase::contains(SyncManager::CONEXION_NUBE) &&
      QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen()) {
    QSqlDatabase dbNube = QSqlDatabase::database(SyncManager::CONEXION_NUBE);

    QString whereClauseNube = "WHERE 1=1 ";
    if (idTiendaFiltro > 0) {
      whereClauseNube += QString("AND s.id_tienda = %1 ").arg(idTiendaFiltro);
    }

    for (int i = 0; i < palabras.size(); ++i) {
      int tokenIdx = i + 1;
      whereClauseNube +=
          QString("AND (a.descripcion LIKE :tok%1 OR a.cod = :tok_exact%1 OR "
                  "b.nombre LIKE :tok%1 OR f.descripcion LIKE :tok%1 OR "
                  "a.notas LIKE :tok%1) ")
              .arg(tokenIdx);
    }

    if (!familiaFiltro.isEmpty()) {
      whereClauseNube += "AND f.descripcion LIKE :fam ";
    }
    if (!fabricanteFiltro.isEmpty()) {
      whereClauseNube += "AND (b.nombre LIKE :fab OR a.descripcion LIKE :fab) ";
    }
    if (!proveedorFiltro.isEmpty()) {
      whereClauseNube += "AND a.cod IN (SELECT lp.cod FROM lineaspedido_nube "
                         "lp JOIN proveedores prov ON lp.idProveedor = "
                         "prov.idProveedor WHERE prov.nombre LIKE :prov) ";
    }

    // Conteo total real de artículos coincidentes en catálogo
    QString sqlCountNube = "SELECT COUNT(DISTINCT a.cod) "
                           "FROM stock_tiendas_nube s "
                           "JOIN articulos a ON s.cod = a.cod "
                           "LEFT JOIN tiendas t ON s.id_tienda = t.id "
                           "LEFT JOIN fabricantes b ON a.fabricante = b.id "
                           "LEFT JOIN familias f ON a.familia = f.id " +
                           whereClauseNube;
    QSqlQuery qCountNube(dbNube);
    qCountNube.prepare(sqlCountNube);
    for (int i = 0; i < palabras.size(); ++i) {
      int tokenIdx = i + 1;
      qCountNube.bindValue(QString(":tok%1").arg(tokenIdx),
                           "%" + palabras[i] + "%");
      qCountNube.bindValue(QString(":tok_exact%1").arg(tokenIdx), palabras[i]);
    }
    if (!familiaFiltro.isEmpty())
      qCountNube.bindValue(":fam", "%" + familiaFiltro + "%");
    if (!fabricanteFiltro.isEmpty())
      qCountNube.bindValue(":fab", "%" + fabricanteFiltro + "%");
    if (!proveedorFiltro.isEmpty())
      qCountNube.bindValue(":prov", "%" + proveedorFiltro + "%");
    if (qCountNube.exec() && qCountNube.next()) {
      totalCoincidencias = qCountNube.value(0).toInt();
    }

    QString sql = "SELECT s.id_tienda, COALESCE(t.nombre, CONCAT('Tienda ', "
                  "s.id_tienda)) as nombre_tienda, "
                  "a.cod, a.descripcion, a.pvp, a.precio_compra, s.stock, 0 as "
                  "stock_min, 0 as stock_max, a.notas, "
                  "COALESCE(b.nombre, '') as fabricante, "
                  "COALESCE(f.descripcion, '') as familia "
                  "FROM stock_tiendas_nube s "
                  "JOIN articulos a ON s.cod = a.cod "
                  "LEFT JOIN tiendas t ON s.id_tienda = t.id "
                  "LEFT JOIN fabricantes b ON a.fabricante = b.id "
                  "LEFT JOIN familias f ON a.familia = f.id " +
                  whereClauseNube;

    if (orden.contains("precio_desc") || orden.contains("caro")) {
      sql += "ORDER BY a.pvp DESC, s.stock DESC ";
    } else if (orden.contains("precio_asc") || orden.contains("barato")) {
      sql += "ORDER BY a.pvp ASC, s.stock DESC ";
    } else if (orden.contains("stock_desc")) {
      sql += "ORDER BY s.stock DESC ";
    } else if (orden.contains("stock_asc")) {
      sql += "ORDER BY s.stock ASC ";
    } else {
      sql += "ORDER BY s.id_tienda ASC, s.stock DESC ";
    }
    sql += QString("LIMIT %1").arg(limite);

    QSqlQuery q(dbNube);
    q.prepare(sql);
    for (int i = 0; i < palabras.size(); ++i) {
      int tokenIdx = i + 1;
      q.bindValue(QString(":tok%1").arg(tokenIdx), "%" + palabras[i] + "%");
      q.bindValue(QString(":tok_exact%1").arg(tokenIdx), palabras[i]);
    }
    if (!familiaFiltro.isEmpty()) {
      q.bindValue(":fam", "%" + familiaFiltro + "%");
    }
    if (!fabricanteFiltro.isEmpty()) {
      q.bindValue(":fab", "%" + fabricanteFiltro + "%");
    }
    if (!proveedorFiltro.isEmpty()) {
      q.bindValue(":prov", "%" + proveedorFiltro + "%");
    }

    if (q.exec()) {
      while (q.next()) {
        QJsonObject art;
        art["tienda"] = q.value("nombre_tienda").toString();
        art["codigo"] = q.value("cod").toString();
        art["nombre"] = q.value("descripcion").toString();
        art["pvp"] = QString::number(q.value("pvp").toDouble(), 'f', 2) + " €";

        if (conf && conf->permisos() &&
            conf->permisos()->tiene("articulos.coste")) {
          art["coste_pvd"] =
              QString::number(q.value("precio_compra").toDouble(), 'f', 2) +
              " €";
        }

        art["stock_actual"] = q.value("stock").toDouble();
        art["stock_minimo"] = q.value("stock_min").toDouble();
        art["stock_maximo"] = q.value("stock_max").toDouble();
        art["notas"] = limpiarTextoHtml(q.value("notas").toString());
        art["familia"] = q.value("familia").toString();
        art["fabricante"] = q.value("fabricante").toString();
        articulosArray.append(art);
      }
      if (!articulosArray.isEmpty()) {
        consultadoNube = true;
      }
    } else {
      qDebug() << "toolConsultarStock: Error SQL Nube:" << q.lastError().text();
    }
  }

  // 2. Si la nube no está abierta o no devolvió datos, consultar bases
  // locales/remotas
  if (!consultadoNube) {
    QStringList conexiones = resolverConexiones(tiendaFiltro);

    for (const QString &connName : conexiones) {
      if (!QSqlDatabase::contains(connName) ||
          !QSqlDatabase::database(connName).isOpen()) {
        continue;
      }

      QSqlDatabase db = QSqlDatabase::database(connName);

      QString whereClauseLocal = "WHERE 1=1 ";
      for (int i = 0; i < palabras.size(); ++i) {
        int tokenIdx = i + 1;
        whereClauseLocal +=
            QString("AND (a.descripcion LIKE :tok%1 OR a.cod = :tok_exact%1 OR "
                    "b.nombre LIKE :tok%1 OR f.descripcion LIKE :tok%1 "
                    "OR a.notas LIKE :tok%1 OR a.cod IN (SELECT c.cod FROM "
                    "codaux c WHERE c.aux = :tok_exact%1)) ")
                .arg(tokenIdx);
      }

      if (!familiaFiltro.isEmpty()) {
        whereClauseLocal += "AND f.descripcion LIKE :fam ";
      }
      if (!fabricanteFiltro.isEmpty()) {
        whereClauseLocal +=
            "AND (b.nombre LIKE :fab OR a.descripcion LIKE :fab) ";
      }
      if (!proveedorFiltro.isEmpty()) {
        whereClauseLocal += "AND a.cod IN (SELECT lp.cod FROM lineaspedido lp "
                            "JOIN proveedores prov ON lp.idProveedor = "
                            "prov.idProveedor WHERE prov.nombre LIKE :prov) ";
      }

      // Conteo total real de artículos en catálogo local
      if (totalCoincidencias == 0) {
        QSqlQuery qCountLocal(db);
        qCountLocal.prepare("SELECT COUNT(DISTINCT a.cod) FROM articulos a "
                            "LEFT JOIN familias f ON a.familia = f.id "
                            "LEFT JOIN fabricantes b ON a.fabricante = b.id " +
                            whereClauseLocal);
        for (int i = 0; i < palabras.size(); ++i) {
          int tokenIdx = i + 1;
          qCountLocal.bindValue(QString(":tok%1").arg(tokenIdx),
                                "%" + palabras[i] + "%");
          qCountLocal.bindValue(QString(":tok_exact%1").arg(tokenIdx),
                                palabras[i]);
        }
        if (!familiaFiltro.isEmpty())
          qCountLocal.bindValue(":fam", "%" + familiaFiltro + "%");
        if (!fabricanteFiltro.isEmpty())
          qCountLocal.bindValue(":fab", "%" + fabricanteFiltro + "%");
        if (!proveedorFiltro.isEmpty())
          qCountLocal.bindValue(":prov", "%" + proveedorFiltro + "%");
        if (qCountLocal.exec() && qCountLocal.next()) {
          totalCoincidencias = qCountLocal.value(0).toInt();
        }
      }

      QString sql =
          "SELECT a.cod, a.descripcion, a.pvp, a.precio_compra, a.min, a.max, "
          "a.notas, COALESCE(f.descripcion, '') as familia, COALESCE(b.nombre, "
          "'') as fabricante, "
          "(SELECT COALESCE(SUM(l.cantidad), 0) FROM lotes l WHERE l.ean = "
          "a.cod) as stock_real "
          "FROM articulos a "
          "LEFT JOIN familias f ON a.familia = f.id "
          "LEFT JOIN fabricantes b ON a.fabricante = b.id " +
          whereClauseLocal;

      if (orden.contains("precio_desc") || orden.contains("caro")) {
        sql += "ORDER BY a.pvp DESC ";
      } else if (orden.contains("precio_asc") || orden.contains("barato")) {
        sql += "ORDER BY a.pvp ASC ";
      } else if (orden.contains("stock_desc")) {
        sql += "ORDER BY stock_real DESC ";
      } else if (orden.contains("stock_asc")) {
        sql += "ORDER BY stock_real ASC ";
      } else {
        sql += "ORDER BY a.descripcion ASC ";
      }

      sql += QString("LIMIT %1").arg(limite);

      QSqlQuery q(db);
      q.prepare(sql);
      for (int i = 0; i < palabras.size(); ++i) {
        int tokenIdx = i + 1;
        q.bindValue(QString(":tok%1").arg(tokenIdx), "%" + palabras[i] + "%");
        q.bindValue(QString(":tok_exact%1").arg(tokenIdx), palabras[i]);
      }
      if (!familiaFiltro.isEmpty()) {
        q.bindValue(":fam", "%" + familiaFiltro + "%");
      }
      if (!fabricanteFiltro.isEmpty()) {
        q.bindValue(":fab", "%" + fabricanteFiltro + "%");
      }
      if (!proveedorFiltro.isEmpty()) {
        q.bindValue(":prov", "%" + proveedorFiltro + "%");
      }

      if (q.exec()) {
        while (q.next()) {
          QJsonObject art;
          art["tienda"] = (connName == "DB" ||
                           (conf && connName == conf->getConexionLocal()))
                              ? "Tienda Local"
                              : connName;
          art["codigo"] = q.value("cod").toString();
          art["nombre"] = q.value("descripcion").toString();
          art["pvp"] =
              QString::number(q.value("pvp").toDouble(), 'f', 2) + " €";

          // Solo mostrar coste si el usuario tiene permisos
          if (conf && conf->permisos() &&
              conf->permisos()->tiene("articulos.coste")) {
            art["coste_pvd"] =
                QString::number(q.value("precio_compra").toDouble(), 'f', 2) +
                " €";
          }

          art["stock_actual"] = q.value("stock_real").toDouble();
          art["stock_minimo"] = q.value("min").toDouble();
          art["stock_maximo"] = q.value("max").toDouble();
          art["notas"] = limpiarTextoHtml(q.value("notas").toString());
          art["familia"] = q.value("familia").toString();
          art["fabricante"] = q.value("fabricante").toString();
          articulosArray.append(art);
        }
      } else {
        qDebug() << "toolConsultarStock SQL Error en" << connName << ":"
                 << q.lastError().text();
      }
    }
  }

  // 3. Fallback inteligente en Composición / Notas Técnicas:
  // Si la búsqueda directa por descripción/marca/familia no arrojó ningún
  // resultado (0 artículos), y tenemos palabras clave, reintentamos buscando si
  // los términos aparecen en 'a.notas' (composición, principios activos como
  // monacolina, silimarina, harpagofito, etc.).
  if (articulosArray.isEmpty() && !palabras.isEmpty()) {
    // A) Intentar fallback en la nube si estaba disponible
    if (consultadoNube ||
        (QSqlDatabase::contains(SyncManager::CONEXION_NUBE) &&
         QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen())) {
      QSqlDatabase dbNube = QSqlDatabase::database(SyncManager::CONEXION_NUBE);
      QString whereNotasNube = "WHERE 1=1 ";
      if (idTiendaFiltro > 0)
        whereNotasNube += QString("AND s.id_tienda = %1 ").arg(idTiendaFiltro);
      for (int i = 0; i < palabras.size(); ++i) {
        whereNotasNube += QString("AND a.notas LIKE :tok_n%1 ").arg(i + 1);
      }
      if (!familiaFiltro.isEmpty())
        whereNotasNube += "AND f.descripcion LIKE :fam ";
      if (!fabricanteFiltro.isEmpty())
        whereNotasNube +=
            "AND (b.nombre LIKE :fab OR a.descripcion LIKE :fab) ";

      QString sqlNotasNube =
          "SELECT s.id_tienda, COALESCE(t.nombre, 'Tienda') as nombre_tienda, "
          "a.cod, a.descripcion, a.pvp, a.precio_compra, s.stock, a.min as "
          "stock_min, "
          "a.max as stock_max, a.notas, COALESCE(f.descripcion, '') as "
          "familia, "
          "COALESCE(b.nombre, '') as fabricante "
          "FROM stock_tiendas_nube s "
          "JOIN articulos a ON s.cod = a.cod "
          "LEFT JOIN tiendas t ON s.id_tienda = t.id "
          "LEFT JOIN fabricantes b ON a.fabricante = b.id "
          "LEFT JOIN familias f ON a.familia = f.id " +
          whereNotasNube;
      if (orden.contains("precio_desc"))
        sqlNotasNube += "ORDER BY a.pvp DESC ";
      else if (orden.contains("precio_asc"))
        sqlNotasNube += "ORDER BY a.pvp ASC ";
      else
        sqlNotasNube += "ORDER BY s.stock DESC, a.descripcion ASC ";
      sqlNotasNube += QString("LIMIT %1").arg(limite);

      QSqlQuery qNN(dbNube);
      qNN.prepare(sqlNotasNube);
      for (int i = 0; i < palabras.size(); ++i) {
        qNN.bindValue(QString(":tok_n%1").arg(i + 1), "%" + palabras[i] + "%");
      }
      if (!familiaFiltro.isEmpty())
        qNN.bindValue(":fam", "%" + familiaFiltro + "%");
      if (!fabricanteFiltro.isEmpty())
        qNN.bindValue(":fab", "%" + fabricanteFiltro + "%");

      if (qNN.exec()) {
        while (qNN.next()) {
          QJsonObject art;
          art["tienda"] = qNN.value("nombre_tienda").toString();
          art["codigo"] = qNN.value("cod").toString();
          art["nombre"] = qNN.value("descripcion").toString();
          art["pvp"] =
              QString::number(qNN.value("pvp").toDouble(), 'f', 2) + " €";
          if (conf && conf->permisos() &&
              conf->permisos()->tiene("articulos.coste")) {
            art["coste_pvd"] =
                QString::number(qNN.value("precio_compra").toDouble(), 'f', 2) +
                " €";
          }
          art["stock_actual"] = qNN.value("stock").toDouble();
          art["stock_minimo"] = qNN.value("stock_min").toDouble();
          art["stock_maximo"] = qNN.value("stock_max").toDouble();
          art["notas"] = limpiarTextoHtml(qNN.value("notas").toString());
          art["familia"] = qNN.value("familia").toString();
          art["fabricante"] = qNN.value("fabricante").toString();
          art["coincidencia"] =
              "Encontrado en composición / ingredientes (notas técnicas)";
          articulosArray.append(art);
        }
      }
    }

    // B) Intentar fallback en bases locales si aún no hay resultados
    if (articulosArray.isEmpty()) {
      QStringList conexiones = resolverConexiones(tiendaFiltro);
      for (const QString &connName : conexiones) {
        if (!QSqlDatabase::contains(connName) ||
            !QSqlDatabase::database(connName).isOpen())
          continue;
        QSqlDatabase db = QSqlDatabase::database(connName);

        QString whereNotasLocal = "WHERE 1=1 ";
        for (int i = 0; i < palabras.size(); ++i) {
          whereNotasLocal += QString("AND a.notas LIKE :tok_n%1 ").arg(i + 1);
        }
        if (!familiaFiltro.isEmpty())
          whereNotasLocal += "AND f.descripcion LIKE :fam ";
        if (!fabricanteFiltro.isEmpty())
          whereNotasLocal +=
              "AND (b.nombre LIKE :fab OR a.descripcion LIKE :fab) ";

        QString sqlNotasLocal =
            "SELECT a.cod, a.descripcion, a.pvp, a.precio_compra, a.min, "
            "a.max, "
            "a.notas, COALESCE(f.descripcion, '') as familia, "
            "COALESCE(b.nombre, '') as fabricante, "
            "(SELECT COALESCE(SUM(l.cantidad), 0) FROM lotes l WHERE l.ean = "
            "a.cod) as stock_real "
            "FROM articulos a "
            "LEFT JOIN familias f ON a.familia = f.id "
            "LEFT JOIN fabricantes b ON a.fabricante = b.id " +
            whereNotasLocal;
        if (orden.contains("precio_desc"))
          sqlNotasLocal += "ORDER BY a.pvp DESC ";
        else if (orden.contains("precio_asc"))
          sqlNotasLocal += "ORDER BY a.pvp ASC ";
        else
          sqlNotasLocal += "ORDER BY stock_real DESC, a.descripcion ASC ";
        sqlNotasLocal += QString("LIMIT %1").arg(limite);

        QSqlQuery qNL(db);
        qNL.prepare(sqlNotasLocal);
        for (int i = 0; i < palabras.size(); ++i) {
          qNL.bindValue(QString(":tok_n%1").arg(i + 1),
                        "%" + palabras[i] + "%");
        }
        if (!familiaFiltro.isEmpty())
          qNL.bindValue(":fam", "%" + familiaFiltro + "%");
        if (!fabricanteFiltro.isEmpty())
          qNL.bindValue(":fab", "%" + fabricanteFiltro + "%");

        if (qNL.exec()) {
          while (qNL.next()) {
            QJsonObject art;
            art["tienda"] = (connName == "DB" ||
                             (conf && connName == conf->getConexionLocal()))
                                ? "Tienda Local"
                                : connName;
            art["codigo"] = qNL.value("cod").toString();
            art["nombre"] = qNL.value("descripcion").toString();
            art["pvp"] =
                QString::number(qNL.value("pvp").toDouble(), 'f', 2) + " €";
            if (conf && conf->permisos() &&
                conf->permisos()->tiene("articulos.coste")) {
              art["coste_pvd"] =
                  QString::number(qNL.value("precio_compra").toDouble(), 'f',
                                  2) +
                  " €";
            }
            art["stock_actual"] = qNL.value("stock_real").toDouble();
            art["stock_minimo"] = qNL.value("min").toDouble();
            art["stock_maximo"] = qNL.value("max").toDouble();
            art["notas"] = limpiarTextoHtml(qNL.value("notas").toString());
            art["familia"] = qNL.value("familia").toString();
            art["fabricante"] = qNL.value("fabricante").toString();
            art["coincidencia"] =
                "Encontrado en composición / ingredientes (notas técnicas)";
            articulosArray.append(art);
          }
        }
        if (!articulosArray.isEmpty())
          break;
      }
    }
    if (!articulosArray.isEmpty()) {
      totalCoincidencias = articulosArray.size();
      res["aviso_busqueda"] =
          "Los artículos se han localizado buscando dentro de la composición e "
          "ingredientes (notas técnicas) al no figurar en el nombre comercial.";
    }
  }

  // C) Sugerencia cruzada de fitoterapia si aún no hay resultados:
  // Si la búsqueda sigue vacía, comprobar si el término consultado es un
  // principio activo conocido en la base de fitoterapia (ej. monacolina ->
  // levadura de arroz rojo / colestia) para orientar a la IA
  if (articulosArray.isEmpty() && !palabras.isEmpty()) {
    QList<AreaSaludNatural> areasFito = obtenerConocimientoFitoterapia();
    QStringList terminosRelacionados;
    QString categoriaDetectada;
    for (const AreaSaludNatural &a : areasFito) {
      bool coincide = false;
      for (const QString &tk : a.terminosClave) {
        for (const QString &p : palabras) {
          if (tk.contains(p) || p.contains(tk)) {
            coincide = true;
            break;
          }
        }
        if (coincide)
          break;
      }
      if (!coincide) {
        for (const QString &det : a.detonantes) {
          for (const QString &p : palabras) {
            if (det.contains(p) || p.contains(det)) {
              coincide = true;
              break;
            }
          }
          if (coincide)
            break;
        }
      }
      if (coincide) {
        categoriaDetectada = a.categoria;
        for (const QString &tk : a.terminosClave) {
          if (!terminosRelacionados.contains(tk) && !palabras.contains(tk)) {
            terminosRelacionados.append(tk);
          }
        }
        break;
      }
    }
    if (!terminosRelacionados.isEmpty()) {
      res["sugerencia_fitoterapia"] =
          QString("No se hallaron artículos con el nombre exacto '%1', pero en "
                  "fitoterapia (%2) suele asociarse con los siguientes nombres "
                  "de planta, marcas o principios: %3. Sugiere estos productos "
                  "o consulta mediante 'buscar_por_indicacion'.")
              .arg(termino, categoriaDetectada,
                   terminosRelacionados.mid(0, 6).join(", "));
    }
  }

  int totalReal =
      (totalCoincidencias > 0) ? totalCoincidencias : articulosArray.size();
  res["total_coincidencias"] = totalReal;
  res["total_encontrados"] = totalReal;
  res["mostrados"] = articulosArray.size();
  if (totalReal > articulosArray.size()) {
    res["mensaje"] =
        QString("Se han encontrado %1 artículos en total en el catálogo "
                "(mostrando los primeros %2 según el criterio solicitado).")
            .arg(totalReal)
            .arg(articulosArray.size());
  } else {
    res["mensaje"] =
        QString("Se han encontrado %1 artículos en total.").arg(totalReal);
  }
  if (!familiaFiltro.isEmpty())
    res["filtro_familia"] = familiaFiltro;
  if (!fabricanteFiltro.isEmpty())
    res["filtro_fabricante"] = fabricanteFiltro;
  if (!proveedorFiltro.isEmpty())
    res["filtro_proveedor"] = proveedorFiltro;
  if (!orden.isEmpty())
    res["criterio_orden"] = orden;
  res["articulos"] = articulosArray;
  return res;
}

/**
 * @brief Consulta los artículos cuyo stock está bajo mínimos (optimizado para
 * nube).
 */
QJsonObject AsistenteIA::toolArticulosBajoMinimo(const QJsonObject &args) {
  int limite = args.value("limite").toInt();
  if (limite <= 0)
    limite = args.value("limit").toInt(15);
  if (limite <= 0 || limite > 50)
    limite = 20;

  QString tiendaFiltro = args.value("tienda").toString().trimmed();
  if (tiendaFiltro.isEmpty())
    tiendaFiltro = args.value("store").toString().trimmed();
  if (tiendaFiltro.isEmpty())
    tiendaFiltro = "todas";

  int idTiendaFiltro = resolverIdTiendaFiltro(tiendaFiltro);

  QJsonObject res;
  QJsonArray articulosArray;
  bool consultadoNube = false;

  // 1. Si la nube está disponible, consultar stock_tiendas_nube agrupando por
  // tienda en un solo query
  if (QSqlDatabase::contains(SyncManager::CONEXION_NUBE) &&
      QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen()) {
    QSqlDatabase dbNube = QSqlDatabase::database(SyncManager::CONEXION_NUBE);
    QSqlQuery q(dbNube);
    QString sql = "SELECT s.id_tienda, COALESCE(t.nombre, CONCAT('Tienda ', "
                  "s.id_tienda)) AS nombre_tienda, "
                  "a.cod, a.descripcion, a.pvp, a.precio_compra, a.min as "
                  "stock_min, a.max as stock_max, "
                  "SUM(s.cantidad) AS stock_real, "
                  "COALESCE(b.nombre, '') AS fabricante, "
                  "COALESCE(f.descripcion, '') AS familia "
                  "FROM stock_tiendas_nube s "
                  "JOIN articulos a ON s.cod = a.cod "
                  "LEFT JOIN tiendas t ON s.id_tienda = t.id "
                  "LEFT JOIN fabricantes b ON a.fabricante = b.id "
                  "LEFT JOIN familias f ON a.familia = f.id "
                  "WHERE a.min > 0 ";
    if (idTiendaFiltro > 0) {
      sql += QString("AND s.id_tienda = %1 ").arg(idTiendaFiltro);
    }
    sql += "GROUP BY s.id_tienda, t.nombre, a.cod, a.descripcion, a.pvp, "
           "a.precio_compra, a.min, a.max, b.nombre, f.descripcion "
           "HAVING SUM(s.cantidad) <= a.min "
           "ORDER BY (SUM(s.cantidad) - a.min) ASC "
           "LIMIT :limite";

    q.prepare(sql);
    q.bindValue(":limite", limite);

    if (q.exec()) {
      consultadoNube = true;
      while (q.next()) {
        QJsonObject art;
        art["tienda"] = q.value("nombre_tienda").toString();
        art["codigo"] = q.value("cod").toString();
        art["nombre"] = q.value("descripcion").toString();
        art["pvp"] = QString::number(q.value("pvp").toDouble(), 'f', 2) + " €";
        if (conf && conf->permisos() &&
            conf->permisos()->tiene("articulos.coste")) {
          art["coste_pvd"] =
              QString::number(q.value("precio_compra").toDouble(), 'f', 2) +
              " €";
        }
        art["stock_actual"] = q.value("stock_real").toDouble();
        art["stock_minimo"] = q.value("stock_min").toDouble();
        art["stock_maximo"] = q.value("stock_max").toDouble();
        art["fabricante"] = q.value("fabricante").toString();
        art["familia"] = q.value("familia").toString();
        articulosArray.append(art);
      }
    }
  }

  if (!consultadoNube) {
    QStringList conexiones = resolverConexiones(tiendaFiltro);

    for (const QString &connName : conexiones) {
      if (!QSqlDatabase::contains(connName) ||
          !QSqlDatabase::database(connName).isOpen()) {
        continue;
      }

      QSqlDatabase db = QSqlDatabase::database(connName);
      QSqlQuery q(db);
      q.prepare("SELECT a.cod, a.descripcion, a.pvp, a.min, a.max, "
                "(SELECT COALESCE(SUM(l.cantidad), 0) FROM lotes l WHERE l.ean "
                "= a.cod) as stock_real "
                "FROM articulos a "
                "WHERE a.min > 0 AND ((SELECT COALESCE(SUM(l.cantidad), 0) "
                "FROM lotes l WHERE l.ean = a.cod) <= a.min) "
                "ORDER BY ((SELECT COALESCE(SUM(l.cantidad), 0) FROM lotes l "
                "WHERE l.ean = a.cod) - a.min) ASC "
                "LIMIT :limite");
      q.bindValue(":limite", limite);

      if (q.exec()) {
        while (q.next()) {
          QJsonObject art;
          art["tienda"] = (connName == "DB" ||
                           (conf && connName == conf->getConexionLocal()))
                              ? "Tienda Local"
                              : connName;
          art["codigo"] = q.value("cod").toString();
          art["nombre"] = q.value("descripcion").toString();
          art["pvp"] =
              QString::number(q.value("pvp").toDouble(), 'f', 2) + " €";
          art["stock_actual"] = q.value("stock_real").toDouble();
          art["stock_minimo"] = q.value("min").toDouble();
          articulosArray.append(art);
        }
      }
    }
  }

  res["total_bajo_minimo"] = articulosArray.size();
  res["articulos"] = articulosArray;
  return res;
}

/**
 * @brief Resumen de ventas entre dos fechas con soporte de tiendas remotas.
 */
QJsonObject AsistenteIA::toolResumenVentas(const QJsonObject &args) {
  QJsonObject res;

  // Validación de permisos
  if (conf && conf->permisos() && !conf->permisos()->tiene("estadisticas") &&
      !conf->permisos()->tiene("cajas")) {
    res["error"] = "Permiso denegado: El usuario activo no tiene permiso para "
                   "consultar estadísticas o ventas.";
    return res;
  }

  // 1. Fechas
  QString fechaI = args.value("fecha_inicio").toString().trimmed();
  if (fechaI.isEmpty())
    fechaI = args.value("date_from").toString().trimmed();
  if (fechaI.isEmpty())
    fechaI = args.value("start_date").toString().trimmed();
  if (fechaI.isEmpty())
    fechaI = args.value("desde").toString().trimmed();
  if (fechaI.isEmpty())
    fechaI = args.value("fecha").toString().trimmed();
  if (fechaI.isEmpty())
    fechaI = args.value("date").toString().trimmed();
  if (fechaI.isEmpty()) {
    fechaI = QDate::currentDate().toString("yyyy-MM-dd");
  }

  QString fechaF = args.value("fecha_fin").toString().trimmed();
  if (fechaF.isEmpty())
    fechaF = args.value("date_to").toString().trimmed();
  if (fechaF.isEmpty())
    fechaF = args.value("end_date").toString().trimmed();
  if (fechaF.isEmpty())
    fechaF = args.value("hasta").toString().trimmed();
  if (fechaF.isEmpty()) {
    fechaF = fechaI;
  }

  // 2. Filtro de tiendas (soporte para una, varias o todas)
  QString tiendaFiltro = args.value("tienda").toString().trimmed();
  if (tiendaFiltro.isEmpty())
    tiendaFiltro = args.value("tiendas").toString().trimmed();
  if (tiendaFiltro.isEmpty())
    tiendaFiltro = args.value("store").toString().trimmed();
  if (tiendaFiltro.isEmpty())
    tiendaFiltro = "todas";

  QList<int> idsTiendas = resolverIdsTiendasFiltro(tiendaFiltro);

  // 3. Filtros adicionales de línea: familia, fabricante, producto
  QString familia = args.value("familia").toString().trimmed();
  if (familia.isEmpty())
    familia = args.value("categoria").toString().trimmed();
  bool familiaNegativa = false;
  if (familia.contains("no alimentacion", Qt::CaseInsensitive) ||
      familia.contains("no alimentación", Qt::CaseInsensitive) ||
      familia.contains("sin alimentacion", Qt::CaseInsensitive)) {
    familiaNegativa = true;
    familia = "Alimentaci";
  }

  // Pre-resolución inteligente de familias:
  // Si el usuario especifica una familia (ej. 'alimentación', 'cosmética'),
  // buscamos todas las familias que coincidan en la tabla familias para incluir
  // todas sus subfamilias (ej. Alimentación bio, sin gluten, etc.)
  QStringList nombresFamiliasCoincidentes;
  QStringList idsFamiliasCoincidentes;
  if (!familia.isEmpty()) {
    QSqlDatabase dbFam = obtenerBaseDatos();
    if (dbFam.isOpen()) {
      QSqlQuery qFam(dbFam);
      QString famLimpia = familia;
      famLimpia.replace("á", "a")
          .replace("é", "e")
          .replace("í", "i")
          .replace("ó", "o")
          .replace("ú", "u");
      qFam.prepare(
          "SELECT id, descripcion FROM familias WHERE LOWER(descripcion) LIKE "
          ":f1 OR LOWER(descripcion) LIKE :f2");
      qFam.bindValue(":f1", "%" + familia.toLower() + "%");
      qFam.bindValue(":f2", "%" + famLimpia.toLower() + "%");
      if (qFam.exec()) {
        while (qFam.next()) {
          idsFamiliasCoincidentes.append(qFam.value("id").toString());
          nombresFamiliasCoincidentes.append(
              qFam.value("descripcion").toString());
        }
      }
    }
  }

  QString fabricante = args.value("fabricante").toString().trimmed();
  if (fabricante.isEmpty())
    fabricante = args.value("marca").toString().trimmed();

  QString producto = args.value("producto").toString().trimmed();
  if (producto.isEmpty())
    producto = args.value("articulo").toString().trimmed();
  if (producto.isEmpty())
    producto = args.value("termino").toString().trimmed();

  bool hayFiltrosDetalle =
      (!familia.isEmpty() || !fabricante.isEmpty() || !producto.isEmpty());

  // Control de ventas oficiales vs serie B (por defecto SOLO datos oficiales)
  bool incluirSerieB = args.value("incluir_serie_b").toBool(false);
  if (!incluirSerieB)
    incluirSerieB = args.value("consolidado").toBool(false);
  if (!incluirSerieB)
    incluirSerieB = args.value("modo_consolidado").toBool(false);
  if (!incluirSerieB)
    incluirSerieB = args.value("serie_b").toBool(false);

  int totalGlobalTickets = 0;
  double totalGlobalVentas = 0.0;
  double totalGlobalUnidades = 0.0;
  double totalGlobalEfectivo = 0.0;
  double totalGlobalTarjeta = 0.0;
  QJsonArray desgloseTiendas;
  QJsonArray topProductosArray;
  QJsonArray desgloseDiasArray;
  bool consultadoNube = false;

  // 1. Priorizar consulta directa a la base consolidada en la nube si está
  // disponible
  QSqlDatabase dbNube = obtenerBaseDatosNube();
  if (dbNube.isOpen()) {

    // Cláusula WHERE común
    QString whereSql = "WHERE v.fecha >= :f1 AND v.fecha <= :f2 ";
    if (!incluirSerieB) {
      whereSql += "AND (v.es_serie_b = 0 AND v.ticket NOT LIKE 'B%') ";
    }
    if (!idsTiendas.isEmpty()) {
      QStringList strIds;
      for (int idT : idsTiendas)
        strIds.append(QString::number(idT));
      whereSql += QString("AND v.id_tienda IN (%1) ").arg(strIds.join(","));
    }
    if (!fabricante.isEmpty())
      whereSql += "AND (v.fabricante LIKE :fab OR v.producto LIKE :fab2) ";
    if (!familia.isEmpty()) {
      if (familiaNegativa) {
        if (!nombresFamiliasCoincidentes.isEmpty()) {
          QStringList escapedNames;
          for (const QString &fn : nombresFamiliasCoincidentes) {
            QString safe = fn;
            safe.replace("'", "''");
            escapedNames.append("'" + safe + "'");
          }
          whereSql +=
              QString("AND (v.familia NOT IN (%1) OR v.familia IS NULL) ")
                  .arg(escapedNames.join(","));
        } else {
          whereSql += "AND (v.familia NOT LIKE :fam OR v.familia IS NULL) ";
        }
      } else {
        if (!nombresFamiliasCoincidentes.isEmpty()) {
          QStringList escapedNames;
          for (const QString &fn : nombresFamiliasCoincidentes) {
            QString safe = fn;
            safe.replace("'", "''");
            escapedNames.append("'" + safe + "'");
          }
          whereSql += QString("AND (v.familia IN (%1) OR v.familia LIKE :fam "
                              "OR v.producto LIKE :fam2) ")
                          .arg(escapedNames.join(","));
        } else {
          whereSql += "AND (v.familia LIKE :fam OR v.producto LIKE :fam2) ";
        }
      }
    }
    if (!producto.isEmpty())
      whereSql += "AND (v.producto LIKE :prod OR v.codigo_articulo = :prod2) ";

    // 1.1 Desglose por tienda y totales
    // No fusionar id_tienda = 0 con Emeicjac (id_tienda = 1): si una tienda
    // sincroniza con id_tienda = 0 por error de configuración, debe mostrarse
    // separada ('Tienda 0') y no mezclarse con Emeicjac.
    QString strIdsLista;
    if (!idsTiendas.isEmpty()) {
      QStringList strIds;
      for (int idT : idsTiendas)
        strIds.append(QString::number(idT));
      strIdsLista = strIds.join(",");
    }

    if (!hayFiltrosDetalle && !incluirSerieB) {
      // Sin filtros de detalle ni serie B: consultar tickets_nube + fpago para
      // obtener los importes netos reales (tras descuentos globales y vales),
      // cuadrando exactamente con Estadísticas, y sumar unidades desde líneas.
      QMap<int, double> unidadesPorTienda;
      QSqlQuery qU(dbNube);
      QString sqlU =
          "SELECT l.id_tienda, COALESCE(SUM(l.cantidad), 0) AS total_unidades "
          "FROM lineasticket_nube l "
          "WHERE l.fecha >= :f1 AND l.fecha <= :f2 AND l.nticket NOT LIKE 'B%' ";
      if (!strIdsLista.isEmpty())
        sqlU += QString("AND l.id_tienda IN (%1) ").arg(strIdsLista);
      sqlU += "GROUP BY l.id_tienda";
      qU.prepare(sqlU);
      qU.bindValue(":f1", fechaI);
      qU.bindValue(":f2", fechaF);
      if (qU.exec()) {
        while (qU.next()) {
          unidadesPorTienda[qU.value("id_tienda").toInt()] =
              qU.value("total_unidades").toDouble();
        }
      }

      QSqlQuery qT(dbNube);
      QString sqlT =
          "SELECT t.id_tienda, "
          "COALESCE(ti.nombre, CONCAT('Tienda ', t.id_tienda)) AS nombre_tienda, "
          "COUNT(*) AS num_tickets, "
          "COALESCE(SUM(t.total), 0) AS total_ventas, "
          "COALESCE(SUM(CASE WHEN COALESCE(fp.efectivo, CASE WHEN t.fpago = 1 THEN 1 ELSE 0 END) = 1 "
          "THEN t.total ELSE 0 END), 0) AS total_efectivo, "
          "COALESCE(SUM(CASE WHEN COALESCE(fp.efectivo, CASE WHEN t.fpago = 1 THEN 1 ELSE 0 END) = 0 "
          "THEN t.total ELSE 0 END), 0) AS total_tarjeta "
          "FROM tickets_nube t "
          "LEFT JOIN tiendas ti ON t.id_tienda = ti.id "
          "LEFT JOIN fpago fp ON t.fpago = fp.id "
          "WHERE t.fecha >= :f1 AND t.fecha <= :f2 ";
      if (!strIdsLista.isEmpty())
        sqlT += QString("AND t.id_tienda IN (%1) ").arg(strIdsLista);
      sqlT += "GROUP BY t.id_tienda, nombre_tienda ORDER BY total_ventas DESC";
      qT.prepare(sqlT);
      qT.bindValue(":f1", fechaI);
      qT.bindValue(":f2", fechaF);

      if (qT.exec()) {
        consultadoNube = true;
        while (qT.next()) {
          int idT = qT.value("id_tienda").toInt();
          int numT = qT.value("num_tickets").toInt();
          double uds = unidadesPorTienda.value(idT, 0.0);
          double vTot = qT.value("total_ventas").toDouble();
          double vEfec = qT.value("total_efectivo").toDouble();
          double vTarj = qT.value("total_tarjeta").toDouble();

          totalGlobalTickets += numT;
          totalGlobalUnidades += uds;
          totalGlobalVentas += vTot;
          totalGlobalEfectivo += vEfec;
          totalGlobalTarjeta += vTarj;

          QJsonObject tInfo;
          tInfo["tienda"] = qT.value("nombre_tienda").toString();
          tInfo["numero_tickets"] = numT;
          tInfo["unidades_vendidas"] = uds;
          tInfo["total_ventas"] = QString::number(vTot, 'f', 2) + " €";
          tInfo["total_efectivo"] = QString::number(vEfec, 'f', 2) + " €";
          tInfo["total_tarjeta"] = QString::number(vTarj, 'f', 2) + " €";
          desgloseTiendas.append(tInfo);
        }
      }
    } else {
      QSqlQuery qT(dbNube);
      QString sqlT =
          "SELECT v.id_tienda, "
          "v.tienda as nombre_tienda, "
          "COUNT(DISTINCT CONCAT(v.id_tienda, '-', v.ticket)) as num_tickets, "
          "COALESCE(SUM(v.cantidad), 0) as total_unidades, "
          "COALESCE(SUM(v.total), 0) as total_ventas, "
          "COALESCE(SUM(CASE WHEN v.forma_pago = 'Efectivo' THEN v.total ELSE 0 END), "
          "0) as total_efectivo, "
          "COALESCE(SUM(CASE WHEN v.forma_pago != 'Efectivo' THEN v.total "
          "ELSE 0 END), 0) as total_tarjeta "
          "FROM vista_ventas_detalladas v " +
          whereSql +
          "GROUP BY v.id_tienda, v.tienda ORDER BY total_ventas DESC";
      qT.prepare(sqlT);
      qT.bindValue(":f1", fechaI);
      qT.bindValue(":f2", fechaF);
      if (!fabricante.isEmpty()) {
        qT.bindValue(":fab", "%" + fabricante + "%");
        qT.bindValue(":fab2", "%" + fabricante + "%");
      }
      if (!familia.isEmpty()) {
        qT.bindValue(":fam", "%" + familia + "%");
        if (!familiaNegativa)
          qT.bindValue(":fam2", "%" + familia + "%");
      }
      if (!producto.isEmpty()) {
        qT.bindValue(":prod", "%" + producto + "%");
        qT.bindValue(":prod2", producto);
      }

      if (qT.exec()) {
        consultadoNube = true;
        while (qT.next()) {
          int numT = qT.value("num_tickets").toInt();
          double uds = qT.value("total_unidades").toDouble();
          double vTot = qT.value("total_ventas").toDouble();
          double vEfec = qT.value("total_efectivo").toDouble();
          double vTarj = qT.value("total_tarjeta").toDouble();

          totalGlobalTickets += numT;
          totalGlobalUnidades += uds;
          totalGlobalVentas += vTot;
          totalGlobalEfectivo += vEfec;
          totalGlobalTarjeta += vTarj;

          QJsonObject tInfo;
          tInfo["tienda"] = qT.value("nombre_tienda").toString();
          tInfo["numero_tickets"] = numT;
          tInfo["unidades_vendidas"] = uds;
          tInfo["total_ventas"] = QString::number(vTot, 'f', 2) + " €";
          tInfo["total_efectivo"] = QString::number(vEfec, 'f', 2) + " €";
          tInfo["total_tarjeta"] = QString::number(vTarj, 'f', 2) + " €";
          desgloseTiendas.append(tInfo);
        }
      }
    }

    // 1.2 Top productos vendidos en ese filtro/tienda/día
    QSqlQuery qP(dbNube);
    QString sqlP = "SELECT v.codigo_articulo, v.producto, "
                   "COALESCE(SUM(v.cantidad), 0) as total_unidades, "
                   "COALESCE(SUM(v.total), 0) as total_ventas "
                   "FROM vista_ventas_detalladas v " +
                   whereSql +
                   "GROUP BY v.codigo_articulo, v.producto ORDER BY "
                   "total_unidades DESC, total_ventas DESC LIMIT 20";
    qP.prepare(sqlP);
    qP.bindValue(":f1", fechaI);
    qP.bindValue(":f2", fechaF);
    if (!fabricante.isEmpty()) {
      qP.bindValue(":fab", "%" + fabricante + "%");
      qP.bindValue(":fab2", "%" + fabricante + "%");
    }
    if (!familia.isEmpty()) {
      qP.bindValue(":fam", "%" + familia + "%");
      if (!familiaNegativa)
        qP.bindValue(":fam2", "%" + familia + "%");
    }
    if (!producto.isEmpty()) {
      qP.bindValue(":prod", "%" + producto + "%");
      qP.bindValue(":prod2", producto);
    }

    if (qP.exec()) {
      int pos = 1;
      while (qP.next()) {
        QJsonObject pInfo;
        pInfo["posicion"] = pos++;
        pInfo["codigo"] = qP.value("codigo_articulo").toString();
        pInfo["producto"] = qP.value("producto").toString();
        pInfo["unidades_vendidas"] = qP.value("total_unidades").toDouble();
        pInfo["total_facturado"] =
            QString::number(qP.value("total_ventas").toDouble(), 'f', 2) + " €";
        topProductosArray.append(pInfo);
      }
    }

    // 1.3 Desglose diario (si el periodo comprende varios días)
    if (fechaI != fechaF || args.value("desglosar_dias").toBool(false) ||
        args.value("desglosar_por_dia").toBool(false)) {
      if (!hayFiltrosDetalle && !incluirSerieB) {
        QMap<QString, double> unidadesPorDia;
        QSqlQuery qUD(dbNube);
        QString sqlUD =
            "SELECT DATE_FORMAT(l.fecha, '%Y-%m-%d') AS f_str, "
            "COALESCE(SUM(l.cantidad), 0) AS total_unidades "
            "FROM lineasticket_nube l "
            "WHERE l.fecha >= :f1 AND l.fecha <= :f2 AND l.nticket NOT LIKE 'B%' ";
        if (!strIdsLista.isEmpty())
          sqlUD += QString("AND l.id_tienda IN (%1) ").arg(strIdsLista);
        sqlUD += "GROUP BY f_str";
        qUD.prepare(sqlUD);
        qUD.bindValue(":f1", fechaI);
        qUD.bindValue(":f2", fechaF);
        if (qUD.exec()) {
          while (qUD.next()) {
            unidadesPorDia[qUD.value("f_str").toString()] =
                qUD.value("total_unidades").toDouble();
          }
        }

        QSqlQuery qD(dbNube);
        QString sqlD =
            "SELECT DATE_FORMAT(t.fecha, '%Y-%m-%d') AS f_str, "
            "CASE DAYOFWEEK(t.fecha) "
            "  WHEN 1 THEN 'Domingo' WHEN 2 THEN 'Lunes' WHEN 3 THEN 'Martes' "
            "  WHEN 4 THEN 'Miércoles' WHEN 5 THEN 'Jueves' WHEN 6 THEN "
            "'Viernes' WHEN 7 THEN 'Sábado' END AS dia_semana, "
            "COUNT(*) AS num_tickets, "
            "COALESCE(SUM(t.total), 0) AS total_ventas, "
            "COALESCE(SUM(CASE WHEN COALESCE(fp.efectivo, CASE WHEN t.fpago = 1 THEN 1 ELSE 0 END) = 1 "
            "THEN t.total ELSE 0 END), 0) AS total_efectivo, "
            "COALESCE(SUM(CASE WHEN COALESCE(fp.efectivo, CASE WHEN t.fpago = 1 THEN 1 ELSE 0 END) = 0 "
            "THEN t.total ELSE 0 END), 0) AS total_tarjeta "
            "FROM tickets_nube t "
            "LEFT JOIN fpago fp ON t.fpago = fp.id "
            "WHERE t.fecha >= :f1 AND t.fecha <= :f2 ";
        if (!strIdsLista.isEmpty())
          sqlD += QString("AND t.id_tienda IN (%1) ").arg(strIdsLista);
        sqlD += "GROUP BY f_str, dia_semana ORDER BY f_str ASC";
        qD.prepare(sqlD);
        qD.bindValue(":f1", fechaI);
        qD.bindValue(":f2", fechaF);
        if (qD.exec()) {
          while (qD.next()) {
            const QString fechaStr = qD.value("f_str").toString();
            QJsonObject dInfo;
            dInfo["fecha"] = fechaStr;
            dInfo["dia_semana"] = qD.value("dia_semana").toString();
            dInfo["numero_tickets"] = qD.value("num_tickets").toInt();
            dInfo["unidades_vendidas"] = unidadesPorDia.value(fechaStr, 0.0);
            dInfo["total_ventas"] =
                QString::number(qD.value("total_ventas").toDouble(), 'f', 2) +
                " €";
            dInfo["total_efectivo"] =
                QString::number(qD.value("total_efectivo").toDouble(), 'f', 2) +
                " €";
            dInfo["total_tarjeta"] =
                QString::number(qD.value("total_tarjeta").toDouble(), 'f', 2) +
                " €";
            desgloseDiasArray.append(dInfo);
          }
        }
      } else {
        QSqlQuery qD(dbNube);
        QString sqlD =
            "SELECT DATE_FORMAT(v.fecha, '%Y-%m-%d') AS f_str, "
            "CASE DAYOFWEEK(v.fecha) "
            "  WHEN 1 THEN 'Domingo' WHEN 2 THEN 'Lunes' WHEN 3 THEN 'Martes' "
            "  WHEN 4 THEN 'Miércoles' WHEN 5 THEN 'Jueves' WHEN 6 THEN "
            "'Viernes' WHEN 7 THEN 'Sábado' END as dia_semana, "
            "COUNT(DISTINCT CONCAT(v.id_tienda, '-', v.ticket)) as num_tickets, "
            "COALESCE(SUM(v.cantidad), 0) as total_unidades, "
            "COALESCE(SUM(v.total), 0) as total_ventas, "
            "COALESCE(SUM(CASE WHEN v.forma_pago = 'Efectivo' THEN v.total ELSE 0 "
            "END), 0) as total_efectivo, "
            "COALESCE(SUM(CASE WHEN v.forma_pago != 'Efectivo' THEN "
            "v.total ELSE 0 END), 0) as total_tarjeta "
            "FROM vista_ventas_detalladas v " +
            whereSql + "GROUP BY f_str, dia_semana ORDER BY f_str ASC";
        qD.prepare(sqlD);
        qD.bindValue(":f1", fechaI);
        qD.bindValue(":f2", fechaF);
        if (!fabricante.isEmpty()) {
          qD.bindValue(":fab", "%" + fabricante + "%");
          qD.bindValue(":fab2", "%" + fabricante + "%");
        }
        if (!familia.isEmpty()) {
          qD.bindValue(":fam", "%" + familia + "%");
          if (!familiaNegativa)
            qD.bindValue(":fam2", "%" + familia + "%");
        }
        if (!producto.isEmpty()) {
          qD.bindValue(":prod", "%" + producto + "%");
          qD.bindValue(":prod2", producto);
        }
        if (qD.exec()) {
          while (qD.next()) {
            QJsonObject dInfo;
            dInfo["fecha"] = qD.value("f_str").toString();
            dInfo["dia_semana"] = qD.value("dia_semana").toString();
            dInfo["numero_tickets"] = qD.value("num_tickets").toInt();
            dInfo["unidades_vendidas"] = qD.value("total_unidades").toDouble();
            dInfo["total_ventas"] =
                QString::number(qD.value("total_ventas").toDouble(), 'f', 2) +
                " €";
            dInfo["total_efectivo"] =
                QString::number(qD.value("total_efectivo").toDouble(), 'f', 2) +
                " €";
            dInfo["total_tarjeta"] =
                QString::number(qD.value("total_tarjeta").toDouble(), 'f', 2) +
                " €";
            desgloseDiasArray.append(dInfo);
          }
        }
      }
    }
  }

  // 2. Fallback a conexiones locales / remotas activas
  if (!consultadoNube) {
    QSqlDatabase dbLocal = obtenerBaseDatos();
    if (dbLocal.isOpen()) {
      if (hayFiltrosDetalle) {
        QString sqlLocal = "SELECT COUNT(DISTINCT l.nticket) as num_tickets, "
                           "COALESCE(SUM(l.cantidad), 0) as total_unidades, "
                           "COALESCE(SUM(l.totallinea), 0) as total_ventas "
                           "FROM lineasticket l "
                           "LEFT JOIN articulos a ON l.cod = a.cod "
                           "LEFT JOIN fabricantes b ON a.fabricante = b.id "
                           "LEFT JOIN familias f ON a.familia = f.id "
                           "WHERE l.fecha >= :f1 AND l.fecha <= :f2 ";
        if (!incluirSerieB)
          sqlLocal += "AND l.nticket NOT LIKE 'B%' ";
        if (!fabricante.isEmpty())
          sqlLocal += "AND (b.nombre LIKE :fab OR l.descripcion LIKE :fab2) ";
        if (!familia.isEmpty()) {
          if (familiaNegativa) {
            if (!idsFamiliasCoincidentes.isEmpty()) {
              sqlLocal +=
                  QString("AND (a.familia NOT IN (%1) OR a.familia IS NULL) ")
                      .arg(idsFamiliasCoincidentes.join(","));
            } else {
              sqlLocal +=
                  "AND (f.descripcion NOT LIKE :fam OR f.descripcion IS NULL) ";
            }
          } else {
            if (!idsFamiliasCoincidentes.isEmpty()) {
              sqlLocal += QString("AND (a.familia IN (%1) OR f.descripcion "
                                  "LIKE :fam OR l.descripcion LIKE :fam2) ")
                              .arg(idsFamiliasCoincidentes.join(","));
            } else {
              sqlLocal +=
                  "AND (f.descripcion LIKE :fam OR l.descripcion LIKE :fam2) ";
            }
          }
        }
        if (!producto.isEmpty())
          sqlLocal += "AND (l.descripcion LIKE :prod OR l.cod = :prod2) ";

        QSqlQuery qLoc(dbLocal);
        qLoc.prepare(sqlLocal);
        qLoc.bindValue(":f1", fechaI);
        qLoc.bindValue(":f2", fechaF);
        if (!fabricante.isEmpty()) {
          qLoc.bindValue(":fab", "%" + fabricante + "%");
          qLoc.bindValue(":fab2", "%" + fabricante + "%");
        }
        if (!familia.isEmpty()) {
          qLoc.bindValue(":fam", "%" + familia + "%");
          if (!familiaNegativa)
            qLoc.bindValue(":fam2", "%" + familia + "%");
        }
        if (!producto.isEmpty()) {
          qLoc.bindValue(":prod", "%" + producto + "%");
          qLoc.bindValue(":prod2", producto);
        }
        if (qLoc.exec() && qLoc.next()) {
          totalGlobalTickets = qLoc.value("num_tickets").toInt();
          totalGlobalUnidades = qLoc.value("total_unidades").toDouble();
          totalGlobalVentas = qLoc.value("total_ventas").toDouble();

          QJsonObject tInfo;
          tInfo["tienda"] = "Local";
          tInfo["numero_tickets"] = totalGlobalTickets;
          tInfo["unidades_vendidas"] = totalGlobalUnidades;
          tInfo["total_ventas"] =
              QString::number(totalGlobalVentas, 'f', 2) + " €";
          desgloseTiendas.append(tInfo);
        }
      } else {
        QStringList conexiones = resolverConexiones(tiendaFiltro);
        for (const QString &connName : conexiones) {
          if (!QSqlDatabase::contains(connName) ||
              !QSqlDatabase::database(connName).isOpen())
            continue;
          QSqlDatabase db = QSqlDatabase::database(connName);
          QSqlQuery q(db);
          QString sqlHeader =
              incluirSerieB
                  ? "SELECT COUNT(*) as num_tickets, "
                    "COALESCE(SUM(t.total), 0) as total_ventas, "
                    "COALESCE(SUM(CASE WHEN f.efectivo = 1 THEN t.total ELSE 0 "
                    "END), 0) as total_efectivo, "
                    "COALESCE(SUM(CASE WHEN f.efectivo = 0 OR f.efectivo IS "
                    "NULL THEN t.total ELSE 0 END), 0) as total_tarjeta "
                    "FROM ("
                    "  SELECT ticket, fpago, total, fecha FROM tickets "
                    "  UNION ALL "
                    "  SELECT ticket, fpago, total, fecha FROM ticketss"
                    ") t "
                    "LEFT JOIN fpago f ON t.fpago = f.id "
                    "WHERE t.fecha >= :f1 AND t.fecha <= :f2"
                  : "SELECT COUNT(*) as num_tickets, "
                    "COALESCE(SUM(t.total), 0) as total_ventas, "
                    "COALESCE(SUM(CASE WHEN f.efectivo = 1 THEN t.total ELSE 0 "
                    "END), 0) as total_efectivo, "
                    "COALESCE(SUM(CASE WHEN f.efectivo = 0 OR f.efectivo IS "
                    "NULL THEN t.total ELSE 0 END), 0) as total_tarjeta "
                    "FROM tickets t "
                    "LEFT JOIN fpago f ON t.fpago = f.id "
                    "WHERE t.fecha >= :f1 AND t.fecha <= :f2";
          q.prepare(sqlHeader);
          q.bindValue(":f1", fechaI);
          q.bindValue(":f2", fechaF);
          if (q.exec() && q.next()) {
            int numT = q.value("num_tickets").toInt();
            double vTot = q.value("total_ventas").toDouble();
            double vEfec = q.value("total_efectivo").toDouble();
            double vTarj = q.value("total_tarjeta").toDouble();

            totalGlobalTickets += numT;
            totalGlobalVentas += vTot;
            totalGlobalEfectivo += vEfec;
            totalGlobalTarjeta += vTarj;

            QJsonObject tInfo;
            tInfo["tienda"] = (connName == "DB" ||
                               (conf && connName == conf->getConexionLocal()))
                                  ? "Tienda Local"
                                  : connName;
            tInfo["numero_tickets"] = numT;
            tInfo["total_ventas"] = QString::number(vTot, 'f', 2) + " €";
            tInfo["total_efectivo"] = QString::number(vEfec, 'f', 2) + " €";
            tInfo["total_tarjeta"] = QString::number(vTarj, 'f', 2) + " €";
            desgloseTiendas.append(tInfo);
          }
        }
      }
    }
  }

  res["tienda_solicitada"] = tiendaFiltro;
  res["fecha_inicio"] = fechaI;
  res["fecha_fin"] = fechaF;
  if (!fabricante.isEmpty())
    res["fabricante_filtrado"] = fabricante;
  if (!familia.isEmpty())
    res["familia_filtrada"] = (familiaNegativa ? "No Alimentación" : familia);
  if (!producto.isEmpty())
    res["producto_filtrado"] = producto;

  // Desambiguación y aclaración de familias:
  if (!nombresFamiliasCoincidentes.isEmpty()) {
    res["familias_coincidentes"] =
        QJsonArray::fromStringList(nombresFamiliasCoincidentes);
    if (nombresFamiliasCoincidentes.size() > 1 && !familiaNegativa) {
      res["nota_aclaracion_familias"] =
          QString("Se han sumado conjuntamente las %1 familias que coinciden "
                  "con '%2': %3. "
                  "Informa al usuario de qué familias se han sumado e indícale "
                  "que si desea el desglose de una sola en concreto, puede "
                  "solicitarla.")
              .arg(QString::number(nombresFamiliasCoincidentes.size()), familia,
                   nombresFamiliasCoincidentes.join(", "));
    }
  } else if (!familia.isEmpty() && !familiaNegativa) {
    QStringList sugerencias;
    QSqlDatabase dbSug = obtenerBaseDatos();
    if (dbSug.isOpen()) {
      QSqlQuery qSug(dbSug);
      qSug.prepare(
          "SELECT descripcion FROM familias ORDER BY descripcion ASC LIMIT 15");
      if (qSug.exec()) {
        while (qSug.next())
          sugerencias.append(qSug.value(0).toString());
      }
    }
    res["requiere_aclaracion"] = true;
    res["tipo_aclaracion"] = "familia";
    res["mensaje_aclaracion"] =
        QString("No se encontró ninguna familia llamada '%1'. Pregunta al "
                "usuario a cuál de las familias disponibles se refiere.")
            .arg(familia);
    res["familias_disponibles_sugeridas"] =
        QJsonArray::fromStringList(sugerencias);
  }

  res["total_facturado"] = QString::number(totalGlobalVentas, 'f', 2) + " €";
  res["total_tickets"] = totalGlobalTickets;
  res["total_unidades_vendidas"] = totalGlobalUnidades;
  res["total_efectivo"] = QString::number(totalGlobalEfectivo, 'f', 2) + " €";
  res["total_tarjeta"] = QString::number(totalGlobalTarjeta, 'f', 2) + " €";
  double ticketMedio =
      (totalGlobalTickets > 0) ? (totalGlobalVentas / totalGlobalTickets) : 0.0;
  res["ticket_medio"] = QString::number(ticketMedio, 'f', 2) + " €";

  if (!topProductosArray.isEmpty())
    res["top_productos_vendidos"] = topProductosArray;
  if (!desgloseDiasArray.isEmpty())
    res["desglose_por_dias"] = desgloseDiasArray;
  res["desglose_por_tienda"] = desgloseTiendas;
  res["tipo_datos"] = incluirSerieB ? "CONSOLIDADO (Oficial + Serie B)"
                                    : "OFICIAL (Serie A / Ventas Fiscales)";
  res["nota_totales"] =
      incluirSerieB
          ? "Los importes corresponden a ventas consolidadas (incluyendo "
            "tickets oficiales y ventas especiales de serie B)."
          : "Los importes corresponden estrictamente a ventas oficiales (Serie "
            "A / tickets fiscales).";
  return res;
}

/**
 * @brief Consulta los últimos arqueos de caja registrados.
 */
QJsonObject AsistenteIA::toolUltimosArqueos(const QJsonObject &args) {
  QJsonObject res;

  // Validación de permisos
  if (conf && conf->permisos() &&
      !conf->permisos()->tiene("cajas.ver_arqueos") &&
      !conf->permisos()->tiene("cajas")) {
    res["error"] = "Permiso denegado: El usuario activo no tiene permiso para "
                   "consultar arqueos de caja.";
    return res;
  }

  int limite = args.value("limite").toInt();
  if (limite <= 0)
    limite = args.value("limit").toInt();
  if (esPeticionDeUnSoloRegistro(obtenerUltimoTextoUsuario(), args)) {
    limite = 1;
  } else if (limite <= 0 || limite > 30) {
    limite = 10;
  }

  QString tiendaFiltro = args.value("tienda").toString().trimmed();
  if (tiendaFiltro.isEmpty())
    tiendaFiltro = args.value("store").toString().trimmed();
  if (tiendaFiltro.isEmpty())
    tiendaFiltro = "todas";

  int idTiendaFiltro = resolverIdTiendaFiltro(tiendaFiltro);

  QJsonArray arqueosArray;
  QJsonArray ultimosPorTiendaArray;
  bool consultadoNube = false;

  // 1. Consultar nube si está disponible
  if (QSqlDatabase::contains(SyncManager::CONEXION_NUBE) &&
      QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen()) {
    QSqlDatabase dbNube = QSqlDatabase::database(SyncManager::CONEXION_NUBE);

    // Si se pide 'todas', obtener el último arqueo de CADA tienda para que
    // ninguna quede fuera
    if (idTiendaFiltro == 0) {
      QSqlQuery qCada(dbNube);
      QString sqlCada =
          "SELECT a.id_local as id, a.id_tienda, DATE_FORMAT(a.fecha, "
          "'%Y-%m-%d') as fecha_fmt, a.hora, a.usuario, "
          "a.ventasEfectivo, a.ventasTarjeta, a.entradas, a.efectivoReal, "
          "a.descuadre, a.efectivoContado, "
          "(COALESCE(a.ventasEfectivo, 0) + COALESCE(a.ventasTarjeta, 0)) as "
          "totalVentas, "
          "COALESCE(t.nombre, CONCAT('Tienda ', a.id_tienda)) as nombre_tienda "
          "FROM arqueos_nube a "
          "LEFT JOIN tiendas t ON a.id_tienda = t.id "
          "INNER JOIN ( "
          "    SELECT id_tienda, MAX(CONCAT(fecha, ' ', hora)) as max_fh "
          "    FROM arqueos_nube GROUP BY id_tienda "
          ") m ON a.id_tienda = m.id_tienda AND CONCAT(a.fecha, ' ', a.hora) = "
          "m.max_fh "
          "ORDER BY a.id_tienda ASC";
      if (qCada.exec(sqlCada)) {
        while (qCada.next()) {
          QJsonObject arq;
          arq["tienda"] = qCada.value("nombre_tienda").toString();
          arq["id"] = qCada.value("id").toInt();
          arq["fecha"] = qCada.value("fecha_fmt").toString();
          arq["hora"] = qCada.value("hora").toString();
          arq["usuario"] = qCada.value("usuario").toString();
          arq["total_ventas"] =
              QString::number(qCada.value("totalVentas").toDouble(), 'f', 2) +
              " €";
          arq["ventas_efectivo"] =
              QString::number(qCada.value("ventasEfectivo").toDouble(), 'f',
                              2) +
              " €";
          arq["ventas_tarjeta"] =
              QString::number(qCada.value("ventasTarjeta").toDouble(), 'f', 2) +
              " €";
          arq["entradas_caja"] =
              QString::number(qCada.value("entradas").toDouble(), 'f', 2) +
              " €";
          arq["efectivo_real"] =
              QString::number(qCada.value("efectivoReal").toDouble(), 'f', 2) +
              " €";
          arq["descuadre"] =
              QString::number(qCada.value("descuadre").toDouble(), 'f', 2) +
              " €";
          arq["efectivo_contado"] =
              QString::number(qCada.value("efectivoContado").toDouble(), 'f',
                              2) +
              " €";
          ultimosPorTiendaArray.append(arq);
        }
      }
    }

    // Obtener historial reciente
    QSqlQuery q(dbNube);
    QString sql =
        "SELECT a.id_local as id, DATE_FORMAT(a.fecha, '%Y-%m-%d') as "
        "fecha_fmt, a.hora, a.usuario, "
        "a.ventasEfectivo, a.ventasTarjeta, a.entradas, a.efectivoReal, "
        "a.descuadre, a.efectivoContado, "
        "(COALESCE(a.ventasEfectivo, 0) + COALESCE(a.ventasTarjeta, 0)) as "
        "totalVentas, "
        "COALESCE(t.nombre, CONCAT('Tienda ', a.id_tienda)) as nombre_tienda "
        "FROM arqueos_nube a "
        "LEFT JOIN tiendas t ON a.id_tienda = t.id ";
    if (idTiendaFiltro > 0) {
      sql += QString("WHERE a.id_tienda = %1 ").arg(idTiendaFiltro);
    }
    sql += "ORDER BY a.fecha DESC, a.hora DESC LIMIT :limite";

    q.prepare(sql);
    q.bindValue(":limite", limite);

    if (q.exec()) {
      consultadoNube = true;
      while (q.next()) {
        QJsonObject arq;
        arq["tienda"] = q.value("nombre_tienda").toString();
        arq["id"] = q.value("id").toInt();
        arq["fecha"] = q.value("fecha_fmt").toString();
        arq["hora"] = q.value("hora").toString();
        arq["usuario"] = q.value("usuario").toString();
        arq["total_ventas"] =
            QString::number(q.value("totalVentas").toDouble(), 'f', 2) + " €";
        arq["ventas_efectivo"] =
            QString::number(q.value("ventasEfectivo").toDouble(), 'f', 2) +
            " €";
        arq["ventas_tarjeta"] =
            QString::number(q.value("ventasTarjeta").toDouble(), 'f', 2) + " €";
        arq["entradas_caja"] =
            QString::number(q.value("entradas").toDouble(), 'f', 2) + " €";
        arq["efectivo_real"] =
            QString::number(q.value("efectivoReal").toDouble(), 'f', 2) + " €";
        arq["descuadre"] =
            QString::number(q.value("descuadre").toDouble(), 'f', 2) + " €";
        arq["efectivo_contado"] =
            QString::number(q.value("efectivoContado").toDouble(), 'f', 2) +
            " €";
        arqueosArray.append(arq);
      }
    }
  }

  if (!consultadoNube || arqueosArray.isEmpty() || idTiendaFiltro == 4 ||
      tiendaFiltro == "local") {
    QStringList conexiones = resolverConexiones(tiendaFiltro);

    for (const QString &connName : conexiones) {
      if (!QSqlDatabase::contains(connName) ||
          !QSqlDatabase::database(connName).isOpen()) {
        continue;
      }

      QSqlDatabase db = QSqlDatabase::database(connName);
      QSqlQuery q(db);
      q.prepare("SELECT id, DATE_FORMAT(fecha, '%Y-%m-%d') as fecha_fmt, hora, "
                "usuario, "
                "ventasEfectivo, ventasTarjeta, entradas, efectivoReal, "
                "descuadre, efectivoContado, "
                "(COALESCE(ventasEfectivo, 0) + COALESCE(ventasTarjeta, 0)) as "
                "totalVentas "
                "FROM arqueos "
                "ORDER BY fecha DESC, hora DESC "
                "LIMIT :limite");
      q.bindValue(":limite", limite);

      if (q.exec()) {
        while (q.next()) {
          QJsonObject arq;
          arq["tienda"] = (connName == "DB" ||
                           (conf && connName == conf->getConexionLocal()))
                              ? "Tienda Local"
                              : connName;
          arq["id"] = q.value("id").toInt();
          arq["fecha"] = q.value("fecha_fmt").toString();
          arq["hora"] = q.value("hora").toString();
          arq["usuario"] = q.value("usuario").toString();
          arq["total_ventas"] =
              QString::number(q.value("totalVentas").toDouble(), 'f', 2) + " €";
          arq["ventas_efectivo"] =
              QString::number(q.value("ventasEfectivo").toDouble(), 'f', 2) +
              " €";
          arq["ventas_tarjeta"] =
              QString::number(q.value("ventasTarjeta").toDouble(), 'f', 2) +
              " €";
          arq["entradas_caja"] =
              QString::number(q.value("entradas").toDouble(), 'f', 2) + " €";
          arq["efectivo_real"] =
              QString::number(q.value("efectivoReal").toDouble(), 'f', 2) +
              " €";
          arq["descuadre"] =
              QString::number(q.value("descuadre").toDouble(), 'f', 2) + " €";
          arq["efectivo_contado"] =
              QString::number(q.value("efectivoContado").toDouble(), 'f', 2) +
              " €";
          arqueosArray.append(arq);
        }
      } else {
        qDebug() << "toolUltimosArqueos SQL Error en" << connName << ":"
                 << q.lastError().text();
      }
    }
  }

  // Calcular estado de caja actual en vivo (hoy)
  QJsonObject cajaEnVivo;
  QString fechaHoy = QDate::currentDate().toString("yyyy-MM-dd");
  QString connLocal = conf ? conf->getConexionLocal() : "DB";
  if (QSqlDatabase::contains(connLocal) &&
      QSqlDatabase::database(connLocal).isOpen()) {
    QSqlQuery qHoy(QSqlDatabase::database(connLocal));
    qHoy.prepare("SELECT COUNT(*) as num_tickets, "
                 "COALESCE(SUM(t.total), 0) as total_ventas, "
                 "COALESCE(SUM(CASE WHEN f.efectivo = 1 THEN t.total ELSE 0 "
                 "END), 0) as total_efectivo, "
                 "COALESCE(SUM(CASE WHEN f.efectivo = 0 OR f.efectivo IS NULL "
                 "THEN t.total ELSE 0 END), 0) as total_tarjeta "
                 "FROM tickets t "
                 "LEFT JOIN fpago f ON t.fpago = f.id "
                 "WHERE t.fecha = :f");
    qHoy.bindValue(":f", fechaHoy);
    if (qHoy.exec() && qHoy.next()) {
      cajaEnVivo["fecha"] = fechaHoy;
      cajaEnVivo["tickets_hoy"] = qHoy.value("num_tickets").toInt();
      cajaEnVivo["total_ventas_hoy"] =
          QString::number(qHoy.value("total_ventas").toDouble(), 'f', 2) + " €";
      cajaEnVivo["ventas_efectivo_hoy"] =
          QString::number(qHoy.value("total_efectivo").toDouble(), 'f', 2) +
          " €";
      cajaEnVivo["ventas_tarjeta_hoy"] =
          QString::number(qHoy.value("total_tarjeta").toDouble(), 'f', 2) +
          " €";
      cajaEnVivo["estado_caja"] = "Abierta / En curso";
    }
  }

  res["total_arqueos"] = arqueosArray.size();
  if (!cajaEnVivo.isEmpty()) {
    res["caja_actual_en_curso"] = cajaEnVivo;
  }
  if (!ultimosPorTiendaArray.isEmpty()) {
    res["ultimo_arqueo_de_cada_tienda"] = ultimosPorTiendaArray;
  }
  res["historial_arqueos_recientes"] = arqueosArray;
  res["arqueos"] = arqueosArray;
  return res;
}

/**
 * @brief Busca clientes por nombre, apellidos, teléfono o CIF/NIF (con soporte
 * nube).
 */
QJsonObject AsistenteIA::toolBuscarClientes(const QJsonObject &args) {
  QString termino = args.value("termino").toString().trimmed();
  if (termino.isEmpty())
    termino = args.value("query").toString().trimmed();
  if (termino.isEmpty())
    termino = args.value("search").toString().trimmed();
  if (termino.isEmpty())
    termino = args.value("nombre").toString().trimmed();
  if (termino.isEmpty())
    termino = args.value("cliente").toString().trimmed();
  if (termino.isEmpty())
    termino = args.value("cif").toString().trimmed();
  if (termino.isEmpty())
    termino = args.value("nif").toString().trimmed();
  if (termino.isEmpty())
    termino = args.value("telefono").toString().trimmed();

  QJsonObject res;
  QJsonArray clientesArray;

  // Validación de permisos de acceso a datos personales de clientes (GDPR /
  // LOPD)
  if (conf && conf->permisos() && !conf->permisos()->tiene("clientes")) {
    res["error"] = "Permiso denegado: El usuario activo no tiene autorización "
                   "para acceder a los datos de clientes.";
    return res;
  }

  if (termino.isEmpty()) {
    res["error"] = "Término de búsqueda de cliente vacío";
    return res;
  }

  QSqlDatabase db;
  if (QSqlDatabase::contains(SyncManager::CONEXION_NUBE) &&
      QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen()) {
    db = QSqlDatabase::database(SyncManager::CONEXION_NUBE);
  } else {
    db = obtenerBaseDatos();
  }

  if (!db.isOpen()) {
    res["error"] = "Base de datos no disponible";
    return res;
  }

  QSqlQuery q(db);
  QStringList palabras = termino.split(" ", Qt::SkipEmptyParts);
  QString sql =
      "SELECT idCliente, nombre, apellidos, telefono, telefono2, mail, nif, "
      "direccion, localidad, provincia FROM clientes WHERE ";

  if (palabras.size() > 1) {
    QStringList condiciones;
    for (int i = 0; i < palabras.size(); ++i) {
      condiciones.append(
          QString("(nombre LIKE :p%1 OR apellidos LIKE :p%1)").arg(i));
    }
    sql += "(" + condiciones.join(" AND ") +
           ") OR (CONCAT(nombre, ' ', apellidos) LIKE :termCompleto) ";
  } else {
    sql += "(nombre LIKE :termCompleto OR apellidos LIKE :termCompleto OR "
           "telefono LIKE :termCompleto OR telefono2 LIKE :termCompleto OR nif "
           "LIKE :termCompleto OR idCliente = :idDirecto) ";
  }
  sql += "ORDER BY idCliente ASC LIMIT 20";

  q.prepare(sql);
  q.bindValue(":termCompleto", "%" + termino + "%");
  q.bindValue(":idDirecto", termino.toInt());
  for (int i = 0; i < palabras.size(); ++i) {
    q.bindValue(QString(":p%1").arg(i), "%" + palabras[i] + "%");
  }

  if (q.exec()) {
    while (q.next()) {
      QJsonObject cli;
      cli["id_cliente"] = q.value("idCliente").toInt();
      cli["nombre_completo"] =
          (q.value("nombre").toString() + " " + q.value("apellidos").toString())
              .trimmed();

      QString tel1 = q.value("telefono").toString().trimmed();
      QString tel2 = q.value("telefono2").toString().trimmed();
      cli["telefono"] =
          !tel1.isEmpty() ? tel1 : (!tel2.isEmpty() ? tel2 : "No registrado");

      QString mail = q.value("mail").toString().trimmed();
      cli["email"] = !mail.isEmpty() ? mail : "No registrado";

      QString nif = q.value("nif").toString().trimmed();
      cli["nif"] = !nif.isEmpty() ? nif : "No registrado";

      QString dir = q.value("direccion").toString().trimmed();
      cli["direccion"] = !dir.isEmpty() ? dir : "No registrada";

      QString loc = q.value("localidad").toString().trimmed();
      cli["localidad"] = !loc.isEmpty() ? loc : "No registrada";

      QString prov = q.value("provincia").toString().trimmed();
      cli["provincia"] = !prov.isEmpty() ? prov : "No registrada";

      clientesArray.append(cli);
    }
  } else {
    qDebug() << "toolBuscarClientes SQL Error:" << q.lastError().text();
  }

  res["total_encontrados"] = clientesArray.size();
  res["clientes"] = clientesArray;
  return res;
}

/**
 * @brief Consulta el historial de compras y los artículos más comprados por un
 * cliente (resuelve por ID o por nombre), o busca compradores de una
 * marca/producto.
 */
QJsonObject AsistenteIA::toolUltimasComprasCliente(const QJsonObject &args) {
  QJsonObject res;

  // Validación de permisos de acceso al historial comercial de clientes (GDPR /
  // LOPD)
  if (conf && conf->permisos() && !conf->permisos()->tiene("clientes")) {
    res["error"] = "Permiso denegado: El usuario activo no tiene autorización "
                   "para consultar compras o clientes.";
    return res;
  }

  int idCliente = args.value("id_cliente").toInt();
  if (idCliente <= 0)
    idCliente = args.value("idCliente").toInt();

  QString nombreCli = args.value("cliente").toString().trimmed();
  if (nombreCli.isEmpty())
    nombreCli = args.value("nombre").toString().trimmed();
  if (nombreCli.isEmpty())
    nombreCli = args.value("fabricante").toString().trimmed();
  if (nombreCli.isEmpty())
    nombreCli = args.value("marca").toString().trimmed();
  if (nombreCli.isEmpty())
    nombreCli = args.value("producto").toString().trimmed();
  if (nombreCli.isEmpty())
    nombreCli = args.value("articulo").toString().trimmed();
  if (nombreCli.isEmpty())
    nombreCli = args.value("brand").toString().trimmed();
  if (nombreCli.isEmpty())
    nombreCli = args.value("query").toString().trimmed();
  if (nombreCli.isEmpty())
    nombreCli = args.value("termino").toString().trimmed();

  int limite = args.value("limite").toInt();
  if (limite <= 0)
    limite = args.value("limit").toInt();
  if (esPeticionDeUnSoloRegistro(obtenerUltimoTextoUsuario(), args)) {
    limite = 1;
  } else if (limite <= 0 || limite > 50) {
    limite = 10;
  }

  QSqlDatabase db;
  bool esNube = false;
  if (QSqlDatabase::contains(SyncManager::CONEXION_NUBE) &&
      QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen()) {
    db = QSqlDatabase::database(SyncManager::CONEXION_NUBE);
    esNube = true;
  } else {
    db = obtenerBaseDatos();
  }

  if (!db.isOpen()) {
    res["error"] = "Base de datos no disponible";
    return res;
  }

  // 0. Comprobar si se solicita un RANKING / TOP de clientes por volumen de
  // compras/gasto
  QString norm = nombreCli.toLower();
  bool esRanking = args.value("top_clientes").toBool() ||
                   args.value("ranking").toBool() || norm.contains("top") ||
                   norm.contains("ranking") || norm.contains("mayor") ||
                   norm.contains("gasto") || norm.contains("volumen") ||
                   norm.contains("todos") ||
                   (idCliente <= 0 && nombreCli.isEmpty());

  if (esRanking) {
    QDate hoy = QDate::currentDate();
    int ano = args.value("ano").toInt();
    if (ano <= 0)
      ano = args.value("year").toInt();
    if (ano <= 0)
      ano = args.value("anyo").toInt();

    // 1. Extraer año si venía en el término de búsqueda
    static const QRegularExpression regAno("\\b(20[123]\\d)\\b");
    QRegularExpressionMatch mTerm = regAno.match(nombreCli);
    if (ano <= 0 && mTerm.hasMatch()) {
      ano = mTerm.captured(1).toInt();
    }

    // 2. Extraer año si venía en el último mensaje del usuario
    if (ano <= 0 && args.value("fecha_inicio").toString().isEmpty()) {
      for (int idx = m_historial.size() - 1; idx >= 0; --idx) {
        QJsonObject msgObj = m_historial[idx].toObject();
        if (msgObj.value("role").toString() == "user") {
          QString txt = msgObj.value("content").toString();
          QRegularExpressionMatch mUser = regAno.match(txt);
          if (mUser.hasMatch()) {
            ano = mUser.captured(1).toInt();
            break;
          }
        }
      }
    }

    QString fechaI = args.value("fecha_inicio").toString().trimmed();
    if (fechaI.isEmpty())
      fechaI = args.value("desde").toString().trimmed();
    if (fechaI.isEmpty()) {
      if (ano > 2000) {
        fechaI = QString("%1-01-01").arg(ano);
      } else {
        fechaI = hoy.addYears(-1).toString("yyyy-MM-dd");
      }
    }
    QString fechaF = args.value("fecha_fin").toString().trimmed();
    if (fechaF.isEmpty())
      fechaF = args.value("hasta").toString().trimmed();
    if (fechaF.isEmpty()) {
      if (ano > 2000) {
        fechaF = QString("%1-12-31").arg(ano);
      } else {
        fechaF = hoy.toString("yyyy-MM-dd");
      }
    }

    QSqlQuery q(db);
    QString sql;
    if (esNube) {
      sql = "SELECT id_cliente, cliente, COALESCE(telefono_cliente, '') as "
            "telefono, "
            "SUM(total) as volumen_compras, COUNT(DISTINCT ticket) as "
            "total_tickets "
            "FROM vista_ventas_detalladas "
            "WHERE fecha >= :f1 AND fecha <= :f2 AND id_cliente > 1 "
            "GROUP BY id_cliente, cliente "
            "ORDER BY volumen_compras DESC "
            "LIMIT :limite";
    } else {
      sql = "SELECT c.idCliente as id_cliente, CONCAT(c.nombre, ' ', "
            "COALESCE(c.apellidos, '')) as cliente, "
            "COALESCE(c.telefono, '') as telefono, "
            "SUM(l.pvp * l.cantidad - l.descuento) as volumen_compras, "
            "COUNT(DISTINCT t.ticket) as total_tickets "
            "FROM lineasticket l "
            "JOIN tickets t ON l.nticket = t.ticket "
            "JOIN clientes c ON t.cliente = c.idCliente "
            "WHERE l.fecha >= :f1 AND l.fecha <= :f2 AND c.idCliente > 1 "
            "GROUP BY c.idCliente "
            "ORDER BY volumen_compras DESC "
            "LIMIT :limite";
    }
    q.prepare(sql);
    q.bindValue(":f1", fechaI);
    q.bindValue(":f2", fechaF);
    q.bindValue(":limite", limite);

    QJsonArray rankingArray;
    if (q.exec()) {
      int pos = 1;
      while (q.next()) {
        QJsonObject item;
        item["posicion"] = pos++;
        item["id_cliente"] = q.value("id_cliente").toInt();
        item["cliente"] = q.value("cliente").toString().trimmed();
        item["volumen_compras"] =
            QString::number(q.value("volumen_compras").toDouble(), 'f', 2) +
            " €";
        item["total_tickets"] = q.value("total_tickets").toInt();
        QString tel = q.value("telefono").toString().trimmed();
        item["telefono"] = !tel.isEmpty() ? tel : "No registrado";
        rankingArray.append(item);
      }
    }
    res["tipo_resultado"] = "ranking_top_clientes_compras";
    res["periodo"] = QString("Del %1 al %2").arg(fechaI, fechaF);
    res["total_clientes"] = rankingArray.size();
    res["top_clientes"] = rankingArray;
    return res;
  }

  if (idCliente <= 0 && nombreCli.isEmpty()) {
    res["error"] = "Debes indicar el nombre del cliente, ID de cliente, o el "
                   "fabricante/producto para buscar sus compradores.";
    return res;
  }

  // Si 'cliente' es un número en string
  bool okNum = false;
  int idDesdeString = nombreCli.toInt(&okNum);
  if (okNum && idDesdeString > 0) {
    idCliente = idDesdeString;
  }

  QString nombreCompleto = "";

  // 1. Si no tenemos idCliente, buscarlo por nombre/apellidos exacto o parcial
  if (idCliente <= 0 && !nombreCli.isEmpty()) {
    QSqlQuery qCli(db);
    QString sqlCli =
        "SELECT idCliente, CONCAT(nombre, ' ', apellidos) as nom FROM clientes "
        "WHERE nombre LIKE :n1 OR apellidos LIKE :n2 OR CONCAT(nombre, ' ', "
        "apellidos) LIKE :n3 "
        "ORDER BY idCliente ASC LIMIT 1";
    qCli.prepare(sqlCli);
    qCli.bindValue(":n1", "%" + nombreCli + "%");
    qCli.bindValue(":n2", "%" + nombreCli + "%");
    qCli.bindValue(":n3", "%" + nombreCli + "%");
    if (qCli.exec() && qCli.next()) {
      idCliente = qCli.value("idCliente").toInt();
      nombreCompleto = qCli.value("nom").toString().trimmed();
    } else {
      // Intentar con la primera palabra si hay varias
      QStringList partes = nombreCli.split(" ", Qt::SkipEmptyParts);
      if (!partes.isEmpty() && partes.first().length() >= 3) {
        QSqlQuery qP(db);
        qP.prepare("SELECT idCliente, CONCAT(nombre, ' ', apellidos) as nom "
                   "FROM clientes "
                   "WHERE nombre LIKE :p OR apellidos LIKE :p ORDER BY "
                   "idCliente ASC LIMIT 1");
        qP.bindValue(":p", "%" + partes.first() + "%");
        if (qP.exec() && qP.next()) {
          idCliente = qP.value("idCliente").toInt();
          nombreCompleto = qP.value("nom").toString().trimmed();
        }
      }
    }
  }

  // 2. Si no es un cliente, buscar si es un fabricante o producto para listar
  // los clientes que lo compraron
  if (idCliente <= 0) {
    QSqlQuery qFab(db);
    QString sqlFab;
    if (esNube) {
      sqlFab = "SELECT DISTINCT id_cliente, cliente, COALESCE(telefono, '') as "
               "telefono, "
               "producto as producto_comprado, fabricante, "
               "DATE_FORMAT(fecha, '%Y-%m-%d') as fecha, tienda "
               "FROM vista_compras_clientes "
               "WHERE (fabricante LIKE :term OR producto LIKE :term2) "
               "ORDER BY fecha DESC LIMIT 20";
    } else {
      sqlFab = "SELECT DISTINCT c.idCliente, CONCAT(c.nombre, ' ', "
               "COALESCE(c.apellidos, '')) as cliente, "
               "COALESCE(c.telefono, '') as telefono, a.descripcion as "
               "producto_comprado, "
               "COALESCE(b.nombre, '') as fabricante, "
               "DATE_FORMAT(l.fecha, '%Y-%m-%d') as fecha, 'Local' as tienda "
               "FROM lineasticket l "
               "JOIN tickets t ON l.nticket = t.ticket "
               "JOIN clientes c ON t.cliente = c.idCliente "
               "JOIN articulos a ON l.cod = a.cod "
               "LEFT JOIN fabricantes b ON a.fabricante = b.id "
               "WHERE (b.nombre LIKE :term OR a.descripcion LIKE :term2) AND "
               "c.idCliente != 1 "
               "ORDER BY l.fecha DESC LIMIT 20";
    }
    qFab.prepare(sqlFab);
    qFab.bindValue(":term", "%" + nombreCli + "%");
    qFab.bindValue(":term2", "%" + nombreCli + "%");
    if (qFab.exec()) {
      QMap<int, QJsonObject> clientesMap;
      int totalCompras = 0;
      while (qFab.next()) {
        int idC = qFab.value(0).toInt();
        QString nombre = qFab.value("cliente").toString().trimmed();
        totalCompras++;

        if (!clientesMap.contains(idC)) {
          QJsonObject cObj;
          cObj["id_cliente"] = idC;
          cObj["cliente"] = nombre;
          cObj["telefono"] = qFab.value("telefono").toString();
          cObj["fabricante"] = qFab.value("fabricante").toString();
          cObj["compras"] = QJsonArray();
          clientesMap[idC] = cObj;
        }

        QJsonObject compraDetalle;
        compraDetalle["producto"] = qFab.value("producto_comprado").toString();
        compraDetalle["fecha"] = qFab.value("fecha").toString();
        compraDetalle["tienda"] = qFab.value("tienda").toString();

        QJsonObject curObj = clientesMap[idC];
        QJsonArray arr = curObj["compras"].toArray();
        arr.append(compraDetalle);
        curObj["compras"] = arr;
        clientesMap[idC] = curObj;
      }

      if (!clientesMap.isEmpty()) {
        QJsonArray clientesFinales;
        for (auto it = clientesMap.begin(); it != clientesMap.end(); ++it) {
          clientesFinales.append(it.value());
        }
        res["tipo_resultado"] =
            "clientes_compradores_por_producto_o_fabricante";
        res["fabricante_o_producto_buscado"] = nombreCli;
        res["total_clientes_distintos"] = clientesFinales.size();
        res["total_compras_registradas"] = totalCompras;
        res["clientes_compradores"] = clientesFinales;
        return res;
      }
    }

    res["error"] = QString("No se encontró ningún cliente ni "
                           "fabricante/producto registrado con el nombre '%1'.")
                       .arg(nombreCli);
    return res;
  }

  if (nombreCompleto.isEmpty()) {
    QSqlQuery qNom(db);
    qNom.prepare("SELECT CONCAT(nombre, ' ', apellidos) as nom FROM clientes "
                 "WHERE idCliente = :id");
    qNom.bindValue(":id", idCliente);
    if (qNom.exec() && qNom.next()) {
      nombreCompleto = qNom.value("nom").toString().trimmed();
    }
  }

  QString fechaI = args.value("fecha_inicio").toString().trimmed();
  if (fechaI.isEmpty())
    fechaI = args.value("date_from").toString().trimmed();
  if (fechaI.isEmpty())
    fechaI = args.value("start_date").toString().trimmed();
  if (fechaI.isEmpty())
    fechaI = args.value("desde").toString().trimmed();

  QString fechaF = args.value("fecha_fin").toString().trimmed();
  if (fechaF.isEmpty())
    fechaF = args.value("date_to").toString().trimmed();
  if (fechaF.isEmpty())
    fechaF = args.value("end_date").toString().trimmed();
  if (fechaF.isEmpty())
    fechaF = args.value("hasta").toString().trimmed();

  int ano = args.value("ano").toInt();
  if (ano <= 0)
    ano = args.value("year").toInt();
  if (ano > 2000) {
    if (fechaI.isEmpty())
      fechaI = QString("%1-01-01").arg(ano);
    if (fechaF.isEmpty())
      fechaF = QString("%1-12-31").arg(ano);
  }

  // 2. Si se consulta si o cuándo el cliente ha comprado un producto concreto
  // (ej. 'Lecidol', 'Colamag')
  QString productoFiltro = args.value("producto").toString().trimmed();
  if (productoFiltro.isEmpty())
    productoFiltro = args.value("articulo").toString().trimmed();
  if (productoFiltro.isEmpty())
    productoFiltro = args.value("item").toString().trimmed();

  if (!productoFiltro.isEmpty()) {
    QJsonArray comprasProdArray;
    QSqlQuery qP(db);
    QString sqlP;
    if (esNube) {
      sqlP = "SELECT v.fecha, v.hora, v.tienda, v.producto, v.cantidad, "
             "v.pvp_unitario, v.total, v.ticket "
             "FROM vista_ventas_detalladas v "
             "WHERE v.id_cliente = :idCli AND (v.producto LIKE :p1 OR "
             "v.codigo_articulo LIKE :p2 OR v.fabricante LIKE :p3) ";
      if (!fechaI.isEmpty())
        sqlP += "AND v.fecha >= :f1 ";
      if (!fechaF.isEmpty())
        sqlP += "AND v.fecha <= :f2 ";
      sqlP += "ORDER BY v.fecha DESC, v.hora DESC LIMIT 20";
    } else {
      sqlP = "SELECT l.fecha, t.hora, 'Local' as tienda, a.descripcion as "
             "producto, l.cantidad, l.pvp as pvp_unitario, "
             "(l.pvp * l.cantidad - l.descuento) as total, t.ticket "
             "FROM lineasticket l "
             "JOIN tickets t ON l.nticket = t.ticket "
             "JOIN articulos a ON l.cod = a.cod "
             "LEFT JOIN fabricantes b ON a.fabricante = b.id "
             "WHERE t.cliente = :idCli AND (a.descripcion LIKE :p1 OR a.cod "
             "LIKE :p2 OR b.nombre LIKE :p3) ";
      if (!fechaI.isEmpty())
        sqlP += "AND l.fecha >= :f1 ";
      if (!fechaF.isEmpty())
        sqlP += "AND l.fecha <= :f2 ";
      sqlP += "ORDER BY l.fecha DESC, t.hora DESC LIMIT 20";
    }
    qP.prepare(sqlP);
    qP.bindValue(":idCli", idCliente);
    qP.bindValue(":p1", "%" + productoFiltro + "%");
    qP.bindValue(":p2", "%" + productoFiltro + "%");
    qP.bindValue(":p3", "%" + productoFiltro + "%");
    if (!fechaI.isEmpty())
      qP.bindValue(":f1", fechaI);
    if (!fechaF.isEmpty())
      qP.bindValue(":f2", fechaF);

    double unidadesTotales = 0.0;
    double gastoTotal = 0.0;

    if (qP.exec()) {
      while (qP.next()) {
        QJsonObject cObj;
        cObj["fecha"] = qP.value("fecha").toString();
        cObj["hora"] = qP.value("hora").toString();
        cObj["tienda"] = qP.value("tienda").toString();
        cObj["producto"] = qP.value("producto").toString();
        double cant = qP.value("cantidad").toDouble();
        double tot = qP.value("total").toDouble();
        unidadesTotales += cant;
        gastoTotal += tot;
        cObj["cantidad"] = cant;
        cObj["pvp_unitario"] =
            QString::number(qP.value("pvp_unitario").toDouble(), 'f', 2) + " €";
        cObj["total_ticket"] = QString::number(tot, 'f', 2) + " €";
        cObj["ticket"] = qP.value("ticket").toString();
        comprasProdArray.append(cObj);
      }
    }

    res["tipo_resultado"] = "compras_producto_especifico_cliente";
    res["cliente"] = nombreCompleto;
    res["id_cliente"] = idCliente;
    res["producto_consultado"] = productoFiltro;
    res["ha_comprado_este_producto"] = !comprasProdArray.isEmpty();
    res["total_veces_comprado"] = comprasProdArray.size();
    res["total_unidades_compradas"] = unidadesTotales;
    res["gasto_total_en_producto"] = QString::number(gastoTotal, 'f', 2) + " €";
    if (!comprasProdArray.isEmpty()) {
      res["ultima_compra_fecha"] =
          comprasProdArray.first().toObject().value("fecha").toString();
      res["primera_compra_fecha"] =
          comprasProdArray.last().toObject().value("fecha").toString();
    }
    res["historial_compras_del_producto"] = comprasProdArray;
    return res;
  }

  // 2. Obtener ranking de artículos más comprados por el cliente
  QJsonArray topArticulosArray;
  {
    QSqlQuery qTop(db);
    QString sqlTop;
    if (esNube) {
      sqlTop = "SELECT l.cod, l.descripcion, SUM(l.cantidad) as "
               "total_unidades, SUM(l.totallinea) as total_euros, "
               "COUNT(DISTINCT t.ticket) as num_tickets_comprado "
               "FROM lineasticket_nube l "
               "JOIN tickets_nube t ON l.id_tienda = t.id_tienda AND l.nticket "
               "= t.ticket "
               "WHERE t.cliente = :idCli AND l.cod != '9999999999999' ";
      if (!fechaI.isEmpty())
        sqlTop += "AND l.fecha >= :f1 ";
      if (!fechaF.isEmpty())
        sqlTop += "AND l.fecha <= :f2 ";
      sqlTop += "GROUP BY l.cod, l.descripcion "
                "ORDER BY total_unidades DESC LIMIT :limite";
    } else {
      sqlTop = "SELECT l.cod, l.descripcion, SUM(l.cantidad) as "
               "total_unidades, SUM(l.totallinea) as total_euros, "
               "COUNT(DISTINCT t.ticket) as num_tickets_comprado "
               "FROM lineasticket l "
               "JOIN tickets t ON l.nticket = t.ticket "
               "WHERE t.cliente = :idCli AND l.cod != '9999999999999' ";
      if (!fechaI.isEmpty())
        sqlTop += "AND l.fecha >= :f1 ";
      if (!fechaF.isEmpty())
        sqlTop += "AND l.fecha <= :f2 ";
      sqlTop += "GROUP BY l.cod, l.descripcion "
                "ORDER BY total_unidades DESC LIMIT :limite";
    }
    qTop.prepare(sqlTop);
    qTop.bindValue(":idCli", idCliente);
    if (!fechaI.isEmpty())
      qTop.bindValue(":f1", fechaI);
    if (!fechaF.isEmpty())
      qTop.bindValue(":f2", fechaF);
    qTop.bindValue(":limite", limite);
    if (qTop.exec()) {
      int pos = 1;
      while (qTop.next()) {
        QJsonObject art;
        art["posicion"] = pos++;
        art["codigo"] = qTop.value("cod").toString();
        art["descripcion"] = qTop.value("descripcion").toString();
        art["unidades_totales_compradas"] =
            qTop.value("total_unidades").toDouble();
        art["gasto_total"] =
            QString::number(qTop.value("total_euros").toDouble(), 'f', 2) +
            " €";
        art["veces_comprado"] = qTop.value("num_tickets_comprado").toInt();
        topArticulosArray.append(art);
      }
    }
  }

  // 3. Obtener últimos tickets
  QJsonArray ticketsArray;
  {
    QSqlQuery qT(db);
    QString sqlT;
    if (esNube) {
      sqlT =
          "SELECT t.id_tienda, t.ticket, DATE_FORMAT(t.fecha, '%Y-%m-%d') as "
          "fecha_fmt, t.hora, t.total, "
          "COALESCE(ti.nombre, CONCAT('Tienda ', t.id_tienda)) as "
          "nombre_tienda "
          "FROM tickets_nube t "
          "LEFT JOIN tiendas ti ON t.id_tienda = ti.id "
          "WHERE t.cliente = :idCli ORDER BY t.fecha DESC, t.hora DESC LIMIT 5";
    } else {
      sqlT = "SELECT t.ticket, DATE_FORMAT(t.fecha, '%Y-%m-%d') as fecha_fmt, "
             "t.hora, t.total, 'Local' as nombre_tienda "
             "FROM tickets t WHERE t.cliente = :idCli ORDER BY t.fecha DESC, "
             "t.hora DESC LIMIT 5";
    }
    qT.prepare(sqlT);
    qT.bindValue(":idCli", idCliente);
    if (qT.exec()) {
      while (qT.next()) {
        QJsonObject tkt;
        int nTicket = qT.value("ticket").toInt();
        tkt["ticket"] = nTicket;
        if (esNube)
          tkt["id_tienda"] = qT.value("id_tienda").toInt();
        tkt["tienda"] = qT.value("nombre_tienda").toString();
        tkt["fecha"] = qT.value("fecha_fmt").toString();
        tkt["hora"] = qT.value("hora").toString();
        tkt["total"] =
            QString::number(qT.value("total").toDouble(), 'f', 2) + " €";
        ticketsArray.append(tkt);
      }
    }
  }

  res["id_cliente"] = idCliente;
  res["cliente_nombre"] = nombreCompleto;
  res["articulos_mas_comprados"] = topArticulosArray;
  res["ultimos_tickets"] = ticketsArray;
  return res;
}

QJsonObject AsistenteIA::toolBuscarPorSintoma(const QJsonObject &args) {
  QString indicacion = args.value("indicacion").toString().trimmed();
  if (indicacion.isEmpty())
    indicacion = args.value("sintoma").toString().trimmed();
  if (indicacion.isEmpty())
    indicacion = args.value("symptom").toString().trimmed();
  if (indicacion.isEmpty())
    indicacion = args.value("termino").toString().trimmed();
  if (indicacion.isEmpty())
    indicacion = args.value("query").toString().trimmed();
  if (indicacion.isEmpty())
    indicacion = args.value("producto").toString().trimmed();

  QJsonObject res;
  QJsonArray productosArray;

  if (indicacion.isEmpty()) {
    res["error"] = "Indicación o término de búsqueda vacío";
    return res;
  }

  QSqlDatabase db;
  bool esNube = false;
  if (QSqlDatabase::contains(SyncManager::CONEXION_NUBE) &&
      QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen()) {
    db = QSqlDatabase::database(SyncManager::CONEXION_NUBE);
    esNube = true;
  } else {
    db = obtenerBaseDatos();
  }

  if (!db.isOpen()) {
    res["error"] = "Base de datos no disponible";
    return res;
  }

  QString stockSubquery = esNube
                              ? "COALESCE((SELECT SUM(s.stock) FROM "
                                "stock_tiendas_nube s WHERE s.cod = a.cod), 0)"
                              : "COALESCE((SELECT SUM(l.cantidad) FROM lotes l "
                                "WHERE l.ean = a.cod), 0)";

  // 1. Extraer tokens limpios sin stop words
  static const QSet<QString> stopWords = {
      "para",      "el",      "la",       "los",       "las",    "un",
      "una",       "unos",    "unas",     "de",        "del",    "al",
      "o",         "y",       "en",       "con",       "por",    "sobre",
      "que",       "se",      "lo",       "como",      "sin",    "mas",
      "menos",     "este",    "esta",     "estos",     "estas",  "algo",
      "algun",     "alguna",  "tenemos",  "tienes",    "hay",    "buscar",
      "buscame",   "dame",    "producto", "productos", "llevan", "contienen",
      "indicados", "indicado"};

  QString limpio = indicacion.toLower();
  limpio.replace(QRegularExpression("[^a-záéíóúüñ0-9]+"), " ");
  QStringList palabras = limpio.split(" ", Qt::SkipEmptyParts);
  QStringList tokens;
  for (const QString &p : palabras) {
    if (!stopWords.contains(p) && p.length() >= 3) {
      tokens.append(p);
    }
  }
  if (tokens.isEmpty() && !indicacion.trimmed().isEmpty()) {
    tokens.append(indicacion.trimmed());
  }

  // 2. Multi-factor Scoring:
  // - Coincidencia de token en Nombre del producto (a.descripcion): +50 pts
  // - Coincidencia de token en Composición / Indicaciones (a.notas): +30 pts
  // - Coincidencia de token en Familia de producto (f.descripcion): +20 pts
  // - Coincidencia de token en Fabricante / Marca (b.nombre): +10 pts
  // - Coincidencia con Áreas de Fitoterapia: Si el token activa un área de
  // salud, sus principios reciben bono de +15 pts en nombre y +10 pts en notas.

  QStringList areaBonusTerms;
  QList<AreaSaludNatural> areas = obtenerConocimientoFitoterapia();
  for (const AreaSaludNatural &area : areas) {
    bool areaActiva = false;
    // 1. Comprobar si coincide con detonantes de dolencia o síntoma
    for (const QString &det : area.detonantes) {
      for (const QString &t : tokens) {
        if (t.contains(det) || det.contains(t)) {
          areaActiva = true;
          break;
        }
      }
      if (areaActiva)
        break;
    }
    // 2. Comprobar bidireccionalmente si coincide con principios activos o
    // plantas clave del área
    if (!areaActiva) {
      for (const QString &tk : area.terminosClave) {
        for (const QString &t : tokens) {
          if (t.contains(tk) || tk.contains(t)) {
            areaActiva = true;
            break;
          }
        }
        if (areaActiva)
          break;
      }
    }
    if (areaActiva) {
      for (const QString &tk : area.terminosClave) {
        if (!areaBonusTerms.contains(tk))
          areaBonusTerms.append(tk);
      }
    }
  }

  // 3. Activación semántica de Áreas de Fitoterapia mediante Embeddings
  QList<ResultadoSimilitud> areasSemanticas =
      IndexadorEmbeddings::instancia()->buscarAreasSimilares(indicacion, 0.40f);
  for (const ResultadoSimilitud &as : areasSemanticas) {
    if (as.cod.startsWith("AREA_")) {
      int areaId = as.cod.mid(5).toInt();
      for (const AreaSaludNatural &area : areas) {
        if (area.id == areaId) {
          for (const QString &tk : area.terminosClave) {
            if (!areaBonusTerms.contains(tk))
              areaBonusTerms.append(tk);
          }
          break;
        }
      }
    }
  }

  // 4. Búsqueda semántica de Artículos mediante Embeddings (Top 50)
  QList<ResultadoSimilitud> articulosSemanticos =
      IndexadorEmbeddings::instancia()->buscarArticulosSimilares(indicacion, 50,
                                                                 0.35f);
  QStringList codigosSemanticos;
  for (const ResultadoSimilitud &resSem : articulosSemanticos) {
    if (!resSem.cod.isEmpty()) {
      QString codLimpio = resSem.cod;
      codLimpio.replace("'", "''");
      codigosSemanticos.append(QString("'%1'").arg(codLimpio));
    }
  }

  QStringList whereConditions;
  QStringList scoreExpressions;

  for (int i = 0; i < tokens.size(); ++i) {
    whereConditions.append(
        QString("(a.descripcion LIKE :tk_desc_%1 OR a.notas LIKE :tk_notas_%1 "
                "OR f.descripcion LIKE :tk_fam_%1 OR b.nombre LIKE :tk_fab_%1)")
            .arg(i));
    scoreExpressions.append(
        QString(
            "(CASE WHEN a.descripcion LIKE :tk_s_desc_%1 THEN 50 ELSE 0 END)")
            .arg(i));
    scoreExpressions.append(
        QString("(CASE WHEN a.notas LIKE :tk_s_notas_%1 THEN 30 ELSE 0 END)")
            .arg(i));
    scoreExpressions.append(
        QString(
            "(CASE WHEN f.descripcion LIKE :tk_s_fam_%1 THEN 20 ELSE 0 END)")
            .arg(i));
    scoreExpressions.append(
        QString("(CASE WHEN b.nombre LIKE :tk_s_fab_%1 THEN 10 ELSE 0 END)")
            .arg(i));
  }

  for (int j = 0; j < areaBonusTerms.size(); ++j) {
    whereConditions.append(
        QString("(a.descripcion LIKE :ab_desc_%1 OR a.notas LIKE :ab_notas_%1)")
            .arg(j));
    scoreExpressions.append(
        QString("(CASE WHEN a.descripcion LIKE :ab_s_desc_%1 THEN 15 WHEN "
                "a.notas LIKE :ab_s_notas_%1 THEN 10 ELSE 0 END)")
            .arg(j));
  }

  // Si hay coincidencias semánticas vectoriales, sumamos un bono de +100 puntos
  // y aseguramos su inclusión en WHERE
  if (!codigosSemanticos.isEmpty()) {
    QString inList = codigosSemanticos.join(",");
    whereConditions.append(QString("(a.cod IN (%1))").arg(inList));
    scoreExpressions.append(
        QString("(CASE WHEN a.cod IN (%1) THEN 100 ELSE 0 END)").arg(inList));
  }

  QString sql = QString("SELECT a.cod, a.descripcion, a.pvp, a.notas, "
                        "COALESCE(b.nombre, '') as fabricante, "
                        "COALESCE(f.descripcion, '') as familia, "
                        "%1 as stock_real, "
                        "(%2) as relevancia "
                        "FROM articulos a "
                        "LEFT JOIN familias f ON a.familia = f.id "
                        "LEFT JOIN fabricantes b ON a.fabricante = b.id "
                        "WHERE %3 "
                        "HAVING relevancia > 0 "
                        "ORDER BY relevancia DESC, stock_real DESC "
                        "LIMIT 12")
                    .arg(stockSubquery, scoreExpressions.join(" + "),
                         whereConditions.join(" OR "));

  QSqlQuery q(db);
  q.prepare(sql);
  for (int i = 0; i < tokens.size(); ++i) {
    QString v = "%" + tokens[i] + "%";
    q.bindValue(QString(":tk_desc_%1").arg(i), v);
    q.bindValue(QString(":tk_notas_%1").arg(i), v);
    q.bindValue(QString(":tk_fam_%1").arg(i), v);
    q.bindValue(QString(":tk_fab_%1").arg(i), v);
    q.bindValue(QString(":tk_s_desc_%1").arg(i), v);
    q.bindValue(QString(":tk_s_notas_%1").arg(i), v);
    q.bindValue(QString(":tk_s_fam_%1").arg(i), v);
    q.bindValue(QString(":tk_s_fab_%1").arg(i), v);
  }
  for (int j = 0; j < areaBonusTerms.size(); ++j) {
    QString vb = "%" + areaBonusTerms[j] + "%";
    q.bindValue(QString(":ab_desc_%1").arg(j), vb);
    q.bindValue(QString(":ab_notas_%1").arg(j), vb);
    q.bindValue(QString(":ab_s_desc_%1").arg(j), vb);
    q.bindValue(QString(":ab_s_notas_%1").arg(j), vb);
  }

  if (q.exec()) {
    while (q.next()) {
      QJsonObject prod;
      prod["codigo"] = q.value("cod").toString();
      prod["producto"] = q.value("descripcion").toString();
      prod["nombre"] = q.value("descripcion").toString();
      prod["pvp"] = QString::number(q.value("pvp").toDouble(), 'f', 2) + " €";
      prod["stock"] = q.value("stock_real").toDouble();
      prod["fabricante"] = q.value("fabricante").toString();
      prod["familia"] = q.value("familia").toString();
      prod["notas"] = limpiarTextoHtml(q.value("notas").toString(), 180);
      productosArray.append(prod);
    }
  }

  res["tipo_resultado"] = "catalogo_fitoterapia_indicaciones";
  res["indicacion_buscada"] = indicacion;
  res["total_encontrados"] = productosArray.size();
  res["productos"] = productosArray;
  return res;
}

/**
 * @brief Obtiene el ranking de artículos más vendidos con filtros por fecha,
 * fabricante, familia o tienda.
 */
QJsonObject AsistenteIA::toolProductosMasVendidos(const QJsonObject &args) {
  QJsonObject res;

  // Validación de permisos
  if (conf && conf->permisos() && !conf->permisos()->tiene("estadisticas") &&
      !conf->permisos()->tiene("articulos")) {
    res["error"] = "Permiso denegado: El usuario activo no tiene permiso para "
                   "consultar estadísticas de ventas.";
    return res;
  }

  QDate hoy = QDate::currentDate();
  QString inicioMes = QDate(hoy.year(), hoy.month(), 1).toString("yyyy-MM-dd");
  QString finMes =
      QDate(hoy.year(), hoy.month(), hoy.daysInMonth()).toString("yyyy-MM-dd");

  int ano = args.value("ano").toInt();
  if (ano <= 0)
    ano = args.value("year").toInt();
  if (ano <= 0)
    ano = args.value("anyo").toInt();

  // 1. Extraer año si venía en el historial de usuario
  if (ano <= 0 && args.value("fecha_inicio").toString().isEmpty()) {
    static const QRegularExpression regAno("\\b(20[123]\\d)\\b");
    for (int idx = m_historial.size() - 1; idx >= 0; --idx) {
      QJsonObject msgObj = m_historial[idx].toObject();
      if (msgObj.value("role").toString() == "user") {
        QString txt = msgObj.value("content").toString().toLower();
        if (txt.contains("este año") || txt.contains("año actual")) {
          ano = hoy.year();
          break;
        }
        QRegularExpressionMatch mUser = regAno.match(txt);
        if (mUser.hasMatch()) {
          ano = mUser.captured(1).toInt();
          break;
        }
      }
    }
  }

  QString fechaI = args.value("fecha_inicio").toString().trimmed();
  if (fechaI.isEmpty())
    fechaI = args.value("date_from").toString().trimmed();
  if (fechaI.isEmpty())
    fechaI = args.value("start_date").toString().trimmed();
  if (fechaI.isEmpty())
    fechaI = args.value("desde").toString().trimmed();
  if (fechaI.isEmpty()) {
    if (ano > 2000) {
      fechaI = QString("%1-01-01").arg(ano);
    } else {
      fechaI = inicioMes;
    }
  }

  QString fechaF = args.value("fecha_fin").toString().trimmed();
  if (fechaF.isEmpty())
    fechaF = args.value("date_to").toString().trimmed();
  if (fechaF.isEmpty())
    fechaF = args.value("end_date").toString().trimmed();
  if (fechaF.isEmpty())
    fechaF = args.value("hasta").toString().trimmed();
  if (fechaF.isEmpty()) {
    if (ano > 2000) {
      fechaF = QString("%1-12-31").arg(ano);
    } else {
      fechaF = finMes;
    }
  }

  QString fabricante = args.value("fabricante").toString().trimmed();
  if (fabricante.isEmpty())
    fabricante = args.value("marca").toString().trimmed();
  if (fabricante.isEmpty())
    fabricante = args.value("brand").toString().trimmed();
  if (fabricante.isEmpty())
    fabricante = args.value("proveedor").toString().trimmed();

  // 2. Extraer fabricante del historial si no se pasó y el usuario preguntaba
  // por una marca
  if (fabricante.isEmpty()) {
    for (int idx = m_historial.size() - 1; idx >= 0; --idx) {
      QJsonObject msgObj = m_historial[idx].toObject();
      if (msgObj.value("role").toString() == "user") {
        QString txt = msgObj.value("content").toString();
        if (txt.contains("kenoi", Qt::CaseInsensitive)) {
          fabricante = "Kenoi";
          break;
        }
        if (txt.contains("nova diet", Qt::CaseInsensitive) ||
            txt.contains("novadiet", Qt::CaseInsensitive)) {
          fabricante = "Nova Diet";
          break;
        }
        if (txt.contains("santiveri", Qt::CaseInsensitive)) {
          fabricante = "Santiveri";
          break;
        }
        if (txt.contains("soria natural", Qt::CaseInsensitive)) {
          fabricante = "Soria Natural";
          break;
        }
        if (txt.contains("sotya", Qt::CaseInsensitive)) {
          fabricante = "Sotya";
          break;
        }
      }
    }
  }

  QString familia = args.value("familia").toString().trimmed();
  bool familiaNegativa = false;
  QString familiaNorm = familia.toLower();
  if (familiaNorm.startsWith("no ") || familiaNorm.startsWith("sin ") ||
      familiaNorm.contains("distinto") || familiaNorm.contains("no aliment") ||
      familiaNorm.contains("no-aliment")) {
    familiaNegativa = true;
    if (familiaNorm.contains("aliment")) {
      familia = "alimenta";
    } else {
      familia = familia.mid(3).trimmed();
    }
  }

  // Pre-resolución inteligente de familias:
  // Si el usuario especifica una familia (ej. 'alimentación', 'cosmética'),
  // buscamos todas las familias que coincidan en la tabla familias para incluir
  // todas sus subfamilias (ej. Alimentación bio, sin gluten, etc.)
  QStringList nombresFamiliasCoincidentes;
  QStringList idsFamiliasCoincidentes;
  if (!familia.isEmpty()) {
    QSqlDatabase dbFam = obtenerBaseDatos();
    if (dbFam.isOpen()) {
      QSqlQuery qFam(dbFam);
      QString famLimpia = familia;
      famLimpia.replace("á", "a")
          .replace("é", "e")
          .replace("í", "i")
          .replace("ó", "o")
          .replace("ú", "u");
      qFam.prepare(
          "SELECT id, descripcion FROM familias WHERE LOWER(descripcion) LIKE "
          ":f1 OR LOWER(descripcion) LIKE :f2");
      qFam.bindValue(":f1", "%" + familia.toLower() + "%");
      qFam.bindValue(":f2", "%" + famLimpia.toLower() + "%");
      if (qFam.exec()) {
        while (qFam.next()) {
          idsFamiliasCoincidentes.append(qFam.value("id").toString());
          nombresFamiliasCoincidentes.append(
              qFam.value("descripcion").toString());
        }
      }
    }
  }

  QString termino = args.value("termino").toString().trimmed();
  if (termino.isEmpty())
    termino = args.value("producto").toString().trimmed();
  if (termino.isEmpty())
    termino = args.value("articulo").toString().trimmed();

  int limite = args.value("limite").toInt();
  if (limite <= 0)
    limite = args.value("limit").toInt(10);
  if (limite <= 0 || limite > 50)
    limite = 10;

  QString tiendaFiltro = args.value("tienda").toString().trimmed();
  if (tiendaFiltro.isEmpty())
    tiendaFiltro = args.value("store").toString().trimmed();
  if (tiendaFiltro.isEmpty())
    tiendaFiltro = "todas";

  int idTiendaFiltro = resolverIdTiendaFiltro(tiendaFiltro);
  QString tNorm = tiendaFiltro.toLower();
  if (idTiendaFiltro == 0 && tNorm != "todas" && tNorm != "all" &&
      tNorm != "red" && !tNorm.isEmpty()) {
    // La IA confundió 'fabricante' o 'producto' y lo pasó en el argumento
    // 'tienda' (ej. tienda: "Santiveri")
    if (fabricante.isEmpty()) {
      fabricante = tiendaFiltro;
    } else if (termino.isEmpty()) {
      termino = tiendaFiltro;
    }
    tiendaFiltro = "todas";
  }

  bool desglosarMeses = args.value("desglosar_por_mes").toBool(false);
  if (!desglosarMeses)
    desglosarMeses = args.value("por_meses").toBool(false);
  if (!desglosarMeses)
    desglosarMeses = args.value("cada_mes").toBool(false);
  if (!desglosarMeses)
    desglosarMeses = args.value("monthly").toBool(false);

  bool consultadoNube = false;
  QJsonArray rankingArray;
  double totalUnidadesGlobal = 0.0;
  double totalEurosGlobal = 0.0;
  int totalReferenciasGlobal = 0;
  QJsonArray totalesTiendasArray;

  // 1. Intentar consultar directamente la base consolidada en la nube si está
  // conectada
  QSqlDatabase dbNube = obtenerBaseDatosNube();
  if (dbNube.isOpen()) {

    // 1.1 Si se solicita o detecta desglose mensual (ej. 'cada mes de 2025')
    if (desglosarMeses) {
      QSqlQuery qM(dbNube);
      QString sqlM = "SELECT DATE_FORMAT(fecha, '%Y-%m') AS mes, "
                     "codigo_articulo, producto, SUM(cantidad) AS unidades, "
                     "SUM(total) AS total_euros "
                     "FROM vista_ventas_detalladas "
                     "WHERE fecha >= :f1 AND fecha <= :f2 ";
      if (idTiendaFiltro > 0) {
        sqlM += QString("AND id_tienda = %1 ").arg(idTiendaFiltro);
      }
      if (!fabricante.isEmpty())
        sqlM += "AND (fabricante LIKE :fab OR producto LIKE :fab2) ";
      if (!familia.isEmpty()) {
        if (familiaNegativa)
          sqlM += "AND (familia NOT LIKE :fam OR familia IS NULL) ";
        else
          sqlM += "AND (familia LIKE :fam OR producto LIKE :fam2) ";
      }
      if (!termino.isEmpty())
        sqlM += "AND (producto LIKE :term OR codigo_articulo = :term2) ";
      sqlM += "GROUP BY mes, codigo_articulo, producto "
              "ORDER BY mes ASC, unidades DESC";

      qM.prepare(sqlM);
      qM.bindValue(":f1", fechaI);
      qM.bindValue(":f2", fechaF);
      if (!fabricante.isEmpty()) {
        qM.bindValue(":fab", "%" + fabricante + "%");
        qM.bindValue(":fab2", "%" + fabricante + "%");
      }
      if (!familia.isEmpty()) {
        qM.bindValue(":fam", "%" + familia + "%");
        if (!familiaNegativa)
          qM.bindValue(":fam2", "%" + familia + "%");
      }
      if (!termino.isEmpty()) {
        qM.bindValue(":term", "%" + termino + "%");
        qM.bindValue(":term2", termino);
      }

      if (qM.exec()) {
        consultadoNube = true;
        QMap<QString, QJsonArray> mesesMap;
        QMap<QString, int> conteoMes;
        while (qM.next()) {
          QString mes = qM.value("mes").toString();
          int cnt = conteoMes.value(mes, 0);
          if (cnt < limite) {
            conteoMes[mes] = cnt + 1;
            QJsonObject item;
            item["posicion"] = cnt + 1;
            item["mes"] = mes;
            item["producto"] = qM.value("producto").toString();
            item["codigo"] = qM.value("codigo_articulo").toString();
            item["unidades_vendidas"] = qM.value("unidades").toDouble();
            item["total_facturado"] =
                QString::number(qM.value("total_euros").toDouble(), 'f', 2) +
                " €";
            mesesMap[mes].append(item);
          }
        }

        QJsonObject mesesObj;
        for (auto it = mesesMap.begin(); it != mesesMap.end(); ++it) {
          mesesObj[it.key()] = it.value();
        }
        res["ranking_por_meses"] = mesesObj;
      }
    }

    // 1.2 Totales globales del filtro (sin límite de ranking)
    {
      QSqlQuery qTot(dbNube);
      QString sqlTot;
      bool necesitaJoins = (!fabricante.isEmpty() || !familia.isEmpty());
      if (necesitaJoins) {
        sqlTot = "SELECT COALESCE(SUM(l.cantidad), 0) as total_unidades, "
                 "COALESCE(SUM(l.totallinea), 0) as total_euros, "
                 "COUNT(DISTINCT l.cod) as total_refs "
                 "FROM lineasticket_nube l "
                 "LEFT JOIN articulos a ON l.cod = a.cod "
                 "LEFT JOIN fabricantes b ON a.fabricante = b.id "
                 "LEFT JOIN familias f ON a.familia = f.id "
                 "WHERE l.fecha >= :f1 AND l.fecha <= :f2 ";
        if (idTiendaFiltro > 0) {
          sqlTot += QString("AND l.id_tienda = %1 ").arg(idTiendaFiltro);
        }
        if (!fabricante.isEmpty())
          sqlTot += "AND (b.nombre LIKE :fab OR l.descripcion LIKE :fab2) ";
        if (!familia.isEmpty()) {
          if (familiaNegativa)
            sqlTot +=
                "AND (f.descripcion NOT LIKE :fam OR f.descripcion IS NULL) ";
          else
            sqlTot +=
                "AND (f.descripcion LIKE :fam OR l.descripcion LIKE :fam2) ";
        }
        if (!termino.isEmpty())
          sqlTot += "AND (l.descripcion LIKE :term OR l.cod = :term2) ";
      } else {
        sqlTot = "SELECT COALESCE(SUM(l.cantidad), 0) as total_unidades, "
                 "COALESCE(SUM(l.totallinea), 0) as total_euros, "
                 "COUNT(DISTINCT l.cod) as total_refs "
                 "FROM lineasticket_nube l "
                 "WHERE l.fecha >= :f1 AND l.fecha <= :f2 ";
        if (idTiendaFiltro > 0) {
          sqlTot += QString("AND l.id_tienda = %1 ").arg(idTiendaFiltro);
        }
        if (!termino.isEmpty())
          sqlTot += "AND (l.descripcion LIKE :term OR l.cod = :term2) ";
      }

      qTot.prepare(sqlTot);
      qTot.bindValue(":f1", fechaI);
      qTot.bindValue(":f2", fechaF);
      if (!fabricante.isEmpty()) {
        qTot.bindValue(":fab", "%" + fabricante + "%");
        qTot.bindValue(":fab2", "%" + fabricante + "%");
      }
      if (!familia.isEmpty()) {
        qTot.bindValue(":fam", "%" + familia + "%");
        if (!familiaNegativa)
          qTot.bindValue(":fam2", "%" + familia + "%");
      }
      if (!termino.isEmpty()) {
        qTot.bindValue(":term", "%" + termino + "%");
        qTot.bindValue(":term2", termino);
      }
      if (qTot.exec() && qTot.next()) {
        totalUnidadesGlobal = qTot.value("total_unidades").toDouble();
        totalEurosGlobal = qTot.value("total_euros").toDouble();
        totalReferenciasGlobal = qTot.value("total_refs").toInt();
      } else {
        qDebug() << "toolProductosMasVendidos qTot error:"
                 << qTot.lastError().text();
      }
    }

    QJsonArray totalesTiendasArray;
    if (idTiendaFiltro == 0) {
      QSqlQuery qTotT(dbNube);
      QString sqlTotT =
          "SELECT l.id_tienda, COALESCE(t.nombre, CONCAT('Tienda ', "
          "l.id_tienda)) as tienda, "
          "SUM(l.cantidad) as total_unidades, SUM(l.totallinea) as total_euros "
          "FROM lineasticket_nube l "
          "LEFT JOIN articulos a ON l.cod = a.cod "
          "LEFT JOIN fabricantes b ON a.fabricante = b.id "
          "LEFT JOIN familias f ON a.familia = f.id "
          "LEFT JOIN tiendas t ON l.id_tienda = t.id "
          "WHERE l.fecha >= :f1 AND l.fecha <= :f2 ";
      if (!fabricante.isEmpty())
        sqlTotT += "AND (b.nombre LIKE :fab OR l.descripcion LIKE :fab2) ";
      if (!familia.isEmpty()) {
        if (familiaNegativa)
          sqlTotT +=
              "AND (f.descripcion NOT LIKE :fam OR f.descripcion IS NULL) ";
        else
          sqlTotT +=
              "AND (f.descripcion LIKE :fam OR l.descripcion LIKE :fam2) ";
      }
      if (!termino.isEmpty())
        sqlTotT += "AND (l.descripcion LIKE :term OR l.cod = :term2) ";
      sqlTotT += "GROUP BY l.id_tienda, t.nombre ORDER BY total_euros DESC";

      qTotT.prepare(sqlTotT);
      qTotT.bindValue(":f1", fechaI);
      qTotT.bindValue(":f2", fechaF);
      if (!fabricante.isEmpty()) {
        qTotT.bindValue(":fab", "%" + fabricante + "%");
        qTotT.bindValue(":fab2", "%" + fabricante + "%");
      }
      if (!familia.isEmpty()) {
        qTotT.bindValue(":fam", "%" + familia + "%");
        if (!familiaNegativa)
          qTotT.bindValue(":fam2", "%" + familia + "%");
      }
      if (!termino.isEmpty()) {
        qTotT.bindValue(":term", "%" + termino + "%");
        qTotT.bindValue(":term2", termino);
      }
      if (qTotT.exec()) {
        while (qTotT.next()) {
          QJsonObject stTot;
          stTot["tienda"] = qTotT.value("tienda").toString();
          stTot["total_unidades"] = qTotT.value("total_unidades").toDouble();
          stTot["total_facturado"] =
              QString::number(qTotT.value("total_euros").toDouble(), 'f', 2) +
              " €";
          totalesTiendasArray.append(stTot);
        }
      }
    }

    QSqlQuery q(dbNube);
    QString sql =
        "SELECT l.cod, l.descripcion, SUM(l.cantidad) as total_unidades, "
        "SUM(l.totallinea) as total_euros, "
        "COALESCE(b.nombre, '') as fabricante, COALESCE(f.descripcion, '') as "
        "familia "
        "FROM lineasticket_nube l "
        "LEFT JOIN articulos a ON l.cod = a.cod "
        "LEFT JOIN fabricantes b ON a.fabricante = b.id "
        "LEFT JOIN familias f ON a.familia = f.id "
        "WHERE l.fecha >= :f1 AND l.fecha <= :f2 ";
    if (idTiendaFiltro > 0) {
      sql += QString("AND l.id_tienda = %1 ").arg(idTiendaFiltro);
    }
    if (!fabricante.isEmpty())
      sql += "AND (b.nombre LIKE :fab OR l.descripcion LIKE :fab2) ";
    if (!familia.isEmpty()) {
      if (familiaNegativa)
        sql += "AND (f.descripcion NOT LIKE :fam OR f.descripcion IS NULL) ";
      else
        sql += "AND (f.descripcion LIKE :fam OR l.descripcion LIKE :fam2) ";
    }
    if (!termino.isEmpty())
      sql += "AND (l.descripcion LIKE :term OR l.cod = :term2) ";
    sql += "GROUP BY l.cod, l.descripcion, b.nombre, f.descripcion "
           "ORDER BY total_unidades DESC LIMIT :limite";

    q.prepare(sql);
    q.bindValue(":f1", fechaI);
    q.bindValue(":f2", fechaF);
    if (!fabricante.isEmpty()) {
      q.bindValue(":fab", "%" + fabricante + "%");
      q.bindValue(":fab2", "%" + fabricante + "%");
    }
    if (!familia.isEmpty()) {
      q.bindValue(":fam", "%" + familia + "%");
      if (!familiaNegativa)
        q.bindValue(":fam2", "%" + familia + "%");
    }
    if (!termino.isEmpty()) {
      q.bindValue(":term", "%" + termino + "%");
      q.bindValue(":term2", termino);
    }
    q.bindValue(":limite", limite);

    if (q.exec()) {
      consultadoNube = true;
      int pos = 1;
      while (q.next()) {
        QJsonObject item;
        item["posicion"] = pos++;
        item["codigo"] = q.value("cod").toString();
        item["nombre"] = q.value("descripcion").toString();
        item["unidades_vendidas"] = q.value("total_unidades").toDouble();
        item["total_facturado"] =
            QString::number(q.value("total_euros").toDouble(), 'f', 2) + " €";
        item["fabricante"] = q.value("fabricante").toString();
        item["familia"] = q.value("familia").toString();
        rankingArray.append(item);
      }

      // Desglose por cada tienda si se consultan todas
      if (idTiendaFiltro == 0) {
        QSqlQuery qT(dbNube);
        QString sqlT = "SELECT l.id_tienda, COALESCE(t.nombre, CONCAT('Tienda "
                       "', l.id_tienda)) as tienda, "
                       "l.cod, l.descripcion, SUM(l.cantidad) as "
                       "total_unidades, SUM(l.totallinea) as total_euros "
                       "FROM lineasticket_nube l "
                       "LEFT JOIN articulos a ON l.cod = a.cod "
                       "LEFT JOIN fabricantes b ON a.fabricante = b.id "
                       "LEFT JOIN familias f ON a.familia = f.id "
                       "LEFT JOIN tiendas t ON l.id_tienda = t.id "
                       "WHERE l.fecha >= :f1 AND l.fecha <= :f2 ";
        if (!fabricante.isEmpty())
          sqlT += "AND (b.nombre LIKE :fab OR l.descripcion LIKE :fab2) ";
        if (!familia.isEmpty()) {
          if (familiaNegativa)
            sqlT +=
                "AND (f.descripcion NOT LIKE :fam OR f.descripcion IS NULL) ";
          else
            sqlT +=
                "AND (f.descripcion LIKE :fam OR l.descripcion LIKE :fam2) ";
        }
        if (!termino.isEmpty())
          sqlT += "AND (l.descripcion LIKE :term OR l.cod = :term2) ";
        sqlT += "GROUP BY l.id_tienda, t.nombre, l.cod, l.descripcion "
                "ORDER BY l.id_tienda ASC, total_unidades DESC";

        qT.prepare(sqlT);
        qT.bindValue(":f1", fechaI);
        qT.bindValue(":f2", fechaF);
        if (!fabricante.isEmpty()) {
          qT.bindValue(":fab", "%" + fabricante + "%");
          qT.bindValue(":fab2", "%" + fabricante + "%");
        }
        if (!familia.isEmpty()) {
          qT.bindValue(":fam", "%" + familia + "%");
          if (!familiaNegativa)
            qT.bindValue(":fam2", "%" + familia + "%");
        }
        if (!termino.isEmpty()) {
          qT.bindValue(":term", "%" + termino + "%");
          qT.bindValue(":term2", termino);
        }

        if (qT.exec()) {
          QMap<int, int> conteoPorTienda;
          QMap<int, QString> nombresTienda;
          QMap<int, QJsonArray> productosPorTienda;
          QJsonArray desgloseTiendasTop1;

          int maxItemsPorTienda = qBound(3, limite, 10);

          while (qT.next()) {
            int idTi = qT.value("id_tienda").toInt();
            int actual = conteoPorTienda.value(idTi, 0);
            if (actual < maxItemsPorTienda) {
              conteoPorTienda[idTi] = actual + 1;
              nombresTienda[idTi] = qT.value("tienda").toString();

              QJsonObject pItem;
              pItem["posicion"] = actual + 1;
              pItem["producto"] = qT.value("descripcion").toString();
              pItem["codigo"] = qT.value("cod").toString();
              pItem["unidades_vendidas"] =
                  qT.value("total_unidades").toDouble();
              pItem["total_facturado"] =
                  QString::number(qT.value("total_euros").toDouble(), 'f', 2) +
                  " €";

              productosPorTienda[idTi].append(pItem);

              if (actual == 0) {
                QJsonObject tItem = pItem;
                tItem["tienda"] = qT.value("tienda").toString();
                desgloseTiendasTop1.append(tItem);
              }
            }
          }

          if (!desgloseTiendasTop1.isEmpty()) {
            res["producto_mas_vendido_en_cada_tienda"] = desgloseTiendasTop1;
          }

          QJsonArray rankingPorTiendaArray;
          for (auto it = productosPorTienda.begin();
               it != productosPorTienda.end(); ++it) {
            QJsonObject storeObj;
            storeObj["id_tienda"] = it.key();
            storeObj["tienda"] = nombresTienda.value(it.key());
            storeObj["top_productos"] = it.value();
            rankingPorTiendaArray.append(storeObj);
          }
          if (!rankingPorTiendaArray.isEmpty()) {
            res["ranking_por_tienda"] = rankingPorTiendaArray;
          }
        }
      }
    } else {
      qDebug() << "toolProductosMasVendidos nube error:"
               << q.lastError().text();
    }
  }

  // 2. Si no se consultó por nube, consultar bases locales / remotas activas
  if (!consultadoNube) {
    QStringList conexiones = resolverConexiones(tiendaFiltro);
    struct ProdVendido {
      QString cod;
      QString nombre;
      double unidades = 0.0;
      double euros = 0.0;
      QString fabricante;
      QString familia;
    };
    QMap<QString, ProdVendido> acumulado;

    for (const QString &connName : conexiones) {
      if (!QSqlDatabase::contains(connName) ||
          !QSqlDatabase::database(connName).isOpen())
        continue;
      QSqlDatabase db = QSqlDatabase::database(connName);
      QSqlQuery q(db);
      QString sql =
          "SELECT l.cod, l.descripcion, SUM(l.cantidad) as total_unidades, "
          "SUM(l.totallinea) as total_euros, "
          "COALESCE(b.nombre, '') as fabricante, COALESCE(f.descripcion, '') "
          "as familia "
          "FROM lineasticket l "
          "LEFT JOIN articulos a ON l.cod = a.cod "
          "LEFT JOIN fabricantes b ON a.fabricante = b.id "
          "LEFT JOIN familias f ON a.familia = f.id "
          "WHERE l.fecha >= :f1 AND l.fecha <= :f2 ";
      if (!fabricante.isEmpty())
        sql += "AND (b.nombre LIKE :fab OR l.descripcion LIKE :fab2) ";
      if (!familia.isEmpty()) {
        if (familiaNegativa) {
          if (!idsFamiliasCoincidentes.isEmpty()) {
            sql += QString("AND (a.familia NOT IN (%1) OR a.familia IS NULL) ")
                       .arg(idsFamiliasCoincidentes.join(","));
          } else {
            sql +=
                "AND (f.descripcion NOT LIKE :fam OR f.descripcion IS NULL) ";
          }
        } else {
          if (!idsFamiliasCoincidentes.isEmpty()) {
            sql += QString("AND (a.familia IN (%1) OR f.descripcion LIKE :fam "
                           "OR l.descripcion LIKE :fam2) ")
                       .arg(idsFamiliasCoincidentes.join(","));
          } else {
            sql += "AND (f.descripcion LIKE :fam OR l.descripcion LIKE :fam2) ";
          }
        }
      }
      if (!termino.isEmpty())
        sql += "AND (l.descripcion LIKE :term OR l.cod = :term2) ";
      sql += "GROUP BY l.cod, l.descripcion, b.nombre, f.descripcion";

      q.prepare(sql);
      q.bindValue(":f1", fechaI);
      q.bindValue(":f2", fechaF);
      if (!fabricante.isEmpty()) {
        q.bindValue(":fab", "%" + fabricante + "%");
        q.bindValue(":fab2", "%" + fabricante + "%");
      }
      if (!familia.isEmpty()) {
        q.bindValue(":fam", "%" + familia + "%");
        q.bindValue(":fam2", "%" + familia + "%");
      }
      if (!termino.isEmpty()) {
        q.bindValue(":term", "%" + termino + "%");
        q.bindValue(":term2", termino);
      }

      if (q.exec()) {
        while (q.next()) {
          QString cod = q.value("cod").toString();
          if (!acumulado.contains(cod)) {
            ProdVendido pv;
            pv.cod = cod;
            pv.nombre = q.value("descripcion").toString();
            pv.fabricante = q.value("fabricante").toString();
            pv.familia = q.value("familia").toString();
            acumulado[cod] = pv;
          }
          acumulado[cod].unidades += q.value("total_unidades").toDouble();
          acumulado[cod].euros += q.value("total_euros").toDouble();
        }
      }
    }

    QList<ProdVendido> lista = acumulado.values();
    std::sort(lista.begin(), lista.end(),
              [](const ProdVendido &a, const ProdVendido &b) {
                return a.unidades > b.unidades;
              });

    // Acumular totales de todas las referencias encontradas en la consulta
    // local
    totalReferenciasGlobal = acumulado.size();
    totalUnidadesGlobal = 0.0;
    totalEurosGlobal = 0.0;
    for (const ProdVendido &pv : lista) {
      totalUnidadesGlobal += pv.unidades;
      totalEurosGlobal += pv.euros;
    }

    int n = qMin(limite, lista.size());
    for (int i = 0; i < n; ++i) {
      QJsonObject item;
      item["posicion"] = i + 1;
      item["codigo"] = lista[i].cod;
      item["nombre"] = lista[i].nombre;
      item["unidades_vendidas"] = lista[i].unidades;
      item["total_facturado"] = QString::number(lista[i].euros, 'f', 2) + " €";
      item["fabricante"] = lista[i].fabricante;
      item["familia"] = lista[i].familia;
      rankingArray.append(item);
    }
  }

  // Salvaguarda: calcular la suma de unidades e importe de los productos que
  // componen el ranking
  double unidadesRanking = 0.0;
  double eurosRanking = 0.0;
  for (const QJsonValue &val : rankingArray) {
    QJsonObject itObj = val.toObject();
    unidadesRanking += itObj.value("unidades_vendidas").toDouble();
    QString eurStr = itObj.value("total_facturado").toString();
    eurStr.remove("€");
    eurStr = eurStr.trimmed();
    eurStr.replace(",", ".");
    eurosRanking += eurStr.toDouble();
  }
  // Si la consulta global devolvió 0 o falló, pero el ranking tiene productos
  // vendidos, utilizar los acumulados del ranking para que el informe no
  // muestre 0.00 € erróneamente
  if ((totalUnidadesGlobal <= 0.0 || totalEurosGlobal <= 0.0) &&
      !rankingArray.isEmpty()) {
    totalUnidadesGlobal = unidadesRanking;
    totalEurosGlobal = eurosRanking;
    if (totalReferenciasGlobal <= 0)
      totalReferenciasGlobal = rankingArray.size();
  }

  res["tipo_resultado"] = "ranking_productos_mas_vendidos";
  res["tienda"] = tiendaFiltro;
  res["fecha_inicio"] = fechaI;
  res["fecha_fin"] = fechaF;
  if (!familia.isEmpty())
    res["familia_filtrada"] = familia;

  // Desambiguación y aclaración de familias:
  if (!nombresFamiliasCoincidentes.isEmpty()) {
    res["familias_coincidentes"] =
        QJsonArray::fromStringList(nombresFamiliasCoincidentes);
    if (nombresFamiliasCoincidentes.size() > 1 && !familiaNegativa) {
      res["nota_aclaracion_familias"] =
          QString("Se han sumado conjuntamente las %1 familias que coinciden "
                  "con '%2': %3. "
                  "Informa al usuario de qué familias se han sumado e indícale "
                  "que si desea el desglose de una sola en concreto, puede "
                  "solicitarla.")
              .arg(QString::number(nombresFamiliasCoincidentes.size()), familia,
                   nombresFamiliasCoincidentes.join(", "));
    }
  } else if (!familia.isEmpty() && !familiaNegativa) {
    // Si no se encontró ninguna familia que coincida, buscar sugerencias para
    // preguntar al usuario
    QStringList sugerencias;
    QSqlDatabase dbSug = obtenerBaseDatos();
    if (dbSug.isOpen()) {
      QSqlQuery qSug(dbSug);
      qSug.prepare(
          "SELECT descripcion FROM familias ORDER BY descripcion ASC LIMIT 15");
      if (qSug.exec()) {
        while (qSug.next())
          sugerencias.append(qSug.value(0).toString());
      }
    }
    res["requiere_aclaracion"] = true;
    res["tipo_aclaracion"] = "familia";
    res["mensaje_aclaracion"] =
        QString("No se encontró ninguna familia llamada '%1'. Pregunta al "
                "usuario a cuál de las familias disponibles se refiere.")
            .arg(familia);
    res["familias_disponibles_sugeridas"] =
        QJsonArray::fromStringList(sugerencias);
  }
  res["unidades_vendidas_en_top_ranking"] = unidadesRanking;
  res["facturado_en_top_ranking"] =
      QString::number(eurosRanking, 'f', 2) + " €";
  res["total_unidades_acumuladas_todas_referencias"] = totalUnidadesGlobal;
  res["total_facturado_acumulado_todas_referencias"] =
      QString::number(totalEurosGlobal, 'f', 2) + " €";
  res["total_referencias_vendidas"] = totalReferenciasGlobal;
  if (!totalesTiendasArray.isEmpty()) {
    res["totales_facturacion_por_tienda"] = totalesTiendasArray;
  }
  if (!rankingArray.isEmpty()) {
    res["producto_numero_1_mas_vendido"] = rankingArray.first().toObject();
  }
  res["total_articulos_ranking"] = rankingArray.size();
  res["ranking"] = rankingArray;

  return res;
}

/**
 * @brief Compara periodos homólogos (ej. mes actual vs mismo mes año anterior)
 * con cálculo exacto de variaciones.
 */
QJsonObject AsistenteIA::toolComparativaVentas(const QJsonObject &args) {
  QJsonObject res;

  // Validación de permisos
  if (conf && conf->permisos() && !conf->permisos()->tiene("estadisticas") &&
      !conf->permisos()->tiene("cajas")) {
    res["error"] = "Permiso denegado: El usuario activo no tiene permiso para "
                   "consultar estadísticas o ventas.";
    return res;
  }

  QDate hoy = QDate::currentDate();
  QDate inicioMes = QDate(hoy.year(), hoy.month(), 1);

  QString fechaI_act = args.value("fecha_inicio").toString().trimmed();
  if (fechaI_act.isEmpty())
    fechaI_act = args.value("start_date").toString().trimmed();
  if (fechaI_act.isEmpty())
    fechaI_act = inicioMes.toString("yyyy-MM-dd");

  QString fechaF_act = args.value("fecha_fin").toString().trimmed();
  if (fechaF_act.isEmpty())
    fechaF_act = args.value("end_date").toString().trimmed();
  if (fechaF_act.isEmpty())
    fechaF_act = hoy.toString("yyyy-MM-dd");

  QDate dtI_act = QDate::fromString(fechaI_act, "yyyy-MM-dd");
  QDate dtF_act = QDate::fromString(fechaF_act, "yyyy-MM-dd");
  if (!dtI_act.isValid())
    dtI_act = inicioMes;
  if (!dtF_act.isValid())
    dtF_act = hoy;

  QString compararCon =
      args.value("comparar_con").toString().trimmed().toLower();
  QDate dtI_ant, dtF_ant;
  if (compararCon.contains("mes")) {
    dtI_ant = dtI_act.addMonths(-1);
    dtF_ant = dtF_act.addMonths(-1);
  } else {
    // Por defecto comparar con el año anterior (periodo homólogo)
    dtI_ant = dtI_act.addYears(-1);
    dtF_ant = dtF_act.addYears(-1);
  }

  QString fechaI_ant = dtI_ant.toString("yyyy-MM-dd");
  QString fechaF_ant = dtF_ant.toString("yyyy-MM-dd");

  QString tiendaFiltro = args.value("tienda").toString().trimmed();
  if (tiendaFiltro.isEmpty())
    tiendaFiltro = args.value("store").toString().trimmed();
  if (tiendaFiltro.isEmpty())
    tiendaFiltro = "todas";

  int idTiendaFiltro = resolverIdTiendaFiltro(tiendaFiltro);

  // Soporte para incluir ventas especiales de serie B / consolidado
  bool incluirSerieB = args.value("incluir_serie_b").toBool(false);
  if (!incluirSerieB)
    incluirSerieB = args.value("serie_b").toBool(false);
  if (!incluirSerieB)
    incluirSerieB = args.value("consolidado").toBool(false);
  if (!incluirSerieB)
    incluirSerieB = args.value("modo_consolidado").toBool(false);

  struct DatosPeriodo {
    QString nombreTienda;
    int tickets = 0;
    double ventas = 0.0;
    double efectivo = 0.0;
    double tarjeta = 0.0;
  };

  QMap<int, DatosPeriodo> datosActual;
  QMap<int, DatosPeriodo> datosAnterior;

  QMap<int, QString> nombresTiendas;
  nombresTiendas[1] = "Emeicjac";
  nombresTiendas[2] = "Casablanca";
  nombresTiendas[3] = "Cervantes";
  nombresTiendas[4] = "Tienda Local";

  // 1. Consultar base consolidada de la nube si está disponible
  if (QSqlDatabase::contains(SyncManager::CONEXION_NUBE) &&
      QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen()) {
    QSqlDatabase dbNube = QSqlDatabase::database(SyncManager::CONEXION_NUBE);

    // Tabla de ventas: tickets_nube o unión con ticketss_nube si se solicita
    // serie B
    QString fromVentasAct =
        incluirSerieB ? "(SELECT id_tienda, ticket, fecha, total, fpago FROM "
                        "tickets_nube WHERE fecha >= :f1 AND fecha <= :f2 "
                        " UNION ALL "
                        " SELECT id_tienda, ticket, fecha, total, fpago FROM "
                        "ticketss_nube WHERE fecha >= :f1 AND fecha <= :f2) t "
                      : "tickets_nube t ";

    QString fromVentasAnt =
        incluirSerieB ? "(SELECT id_tienda, ticket, fecha, total, fpago FROM "
                        "tickets_nube WHERE fecha >= :f1 AND fecha <= :f2 "
                        " UNION ALL "
                        " SELECT id_tienda, ticket, fecha, total, fpago FROM "
                        "ticketss_nube WHERE fecha >= :f1 AND fecha <= :f2) t "
                      : "tickets_nube t ";

    // Consulta periodo actual
    {
      QSqlQuery q(dbNube);
      QString sql =
          "SELECT t.id_tienda, COALESCE(ti.nombre, CONCAT('Tienda ', "
          "t.id_tienda)) as nombre_tienda, "
          "COUNT(*) as num_tickets, COALESCE(SUM(t.total), 0) as total_ventas, "
          "COALESCE(SUM(CASE WHEN t.fpago = 1 THEN t.total ELSE 0 END), 0) as "
          "total_efectivo, "
          "COALESCE(SUM(CASE WHEN t.fpago != 1 THEN t.total ELSE 0 END), 0) as "
          "total_tarjeta "
          "FROM " +
          fromVentasAct +
          "LEFT JOIN tiendas ti ON t.id_tienda = ti.id "
          "WHERE t.fecha >= :f1 AND t.fecha <= :f2 ";
      if (idTiendaFiltro > 0)
        sql += QString("AND t.id_tienda = %1 ").arg(idTiendaFiltro);
      sql += "GROUP BY t.id_tienda, ti.nombre";
      q.prepare(sql);
      q.bindValue(":f1", fechaI_act);
      q.bindValue(":f2", fechaF_act);
      if (q.exec()) {
        while (q.next()) {
          int idT = q.value("id_tienda").toInt();
          DatosPeriodo dp;
          dp.nombreTienda = q.value("nombre_tienda").toString();
          dp.tickets = q.value("num_tickets").toInt();
          dp.ventas = q.value("total_ventas").toDouble();
          dp.efectivo = q.value("total_efectivo").toDouble();
          dp.tarjeta = q.value("total_tarjeta").toDouble();
          datosActual[idT] = dp;
          nombresTiendas[idT] = dp.nombreTienda;
        }
      }
    }

    // Consulta periodo anterior homologo
    {
      QSqlQuery q(dbNube);
      QString sql =
          "SELECT t.id_tienda, COALESCE(ti.nombre, CONCAT('Tienda ', "
          "t.id_tienda)) as nombre_tienda, "
          "COUNT(*) as num_tickets, COALESCE(SUM(t.total), 0) as total_ventas, "
          "COALESCE(SUM(CASE WHEN t.fpago = 1 THEN t.total ELSE 0 END), 0) as "
          "total_efectivo, "
          "COALESCE(SUM(CASE WHEN t.fpago != 1 THEN t.total ELSE 0 END), 0) as "
          "total_tarjeta "
          "FROM " +
          fromVentasAnt +
          "LEFT JOIN tiendas ti ON t.id_tienda = ti.id "
          "WHERE t.fecha >= :f1 AND t.fecha <= :f2 ";
      if (idTiendaFiltro > 0)
        sql += QString("AND t.id_tienda = %1 ").arg(idTiendaFiltro);
      sql += "GROUP BY t.id_tienda, ti.nombre";
      q.prepare(sql);
      q.bindValue(":f1", fechaI_ant);
      q.bindValue(":f2", fechaF_ant);
      if (q.exec()) {
        while (q.next()) {
          int idT = q.value("id_tienda").toInt();
          DatosPeriodo dp;
          dp.nombreTienda = q.value("nombre_tienda").toString();
          dp.tickets = q.value("num_tickets").toInt();
          dp.ventas = q.value("total_ventas").toDouble();
          dp.efectivo = q.value("total_efectivo").toDouble();
          dp.tarjeta = q.value("total_tarjeta").toDouble();
          datosAnterior[idT] = dp;
          nombresTiendas[idT] = dp.nombreTienda;
        }
      }
    }
  } else {
    // Fallback a base de datos local si no hay conexión a la nube
    QSqlDatabase dbLocal = obtenerBaseDatos();
    if (dbLocal.isOpen()) {
      int idLocal = conf ? conf->getIdTienda() : 1;
      QString nomLocal = nombresTiendas.value(idLocal, "Tienda Local");
      nombresTiendas[idLocal] = nomLocal;

      auto consultarPeriodoLocal = [&](const QString &f1, const QString &f2,
                                       DatosPeriodo &dp) {
        QSqlQuery q(dbLocal);
        QString sqlLocal =
            incluirSerieB
                ? "SELECT COUNT(*) as num_tickets, COALESCE(SUM(t.total), 0) "
                  "as total_ventas, "
                  "COALESCE(SUM(CASE WHEN t.fpago = 1 THEN t.total ELSE 0 "
                  "END), 0) as total_efectivo, "
                  "COALESCE(SUM(CASE WHEN t.fpago != 1 THEN t.total ELSE 0 "
                  "END), 0) as total_tarjeta "
                  "FROM (SELECT ticket, fecha, total, fpago FROM tickets WHERE "
                  "fecha >= :f1 AND fecha <= :f2 "
                  "      UNION ALL "
                  "      SELECT ticket, fecha, total, fpago FROM ticketss "
                  "WHERE fecha >= :f1 AND fecha <= :f2) t"
                : "SELECT COUNT(*) as num_tickets, COALESCE(SUM(t.total), 0) "
                  "as total_ventas, "
                  "COALESCE(SUM(CASE WHEN t.fpago = 1 THEN t.total ELSE 0 "
                  "END), 0) as total_efectivo, "
                  "COALESCE(SUM(CASE WHEN t.fpago != 1 THEN t.total ELSE 0 "
                  "END), 0) as total_tarjeta "
                  "FROM tickets t WHERE t.fecha >= :f1 AND t.fecha <= :f2";
        q.prepare(sqlLocal);
        q.bindValue(":f1", f1);
        q.bindValue(":f2", f2);
        if (q.exec() && q.next()) {
          dp.nombreTienda = nomLocal;
          dp.tickets = q.value("num_tickets").toInt();
          dp.ventas = q.value("total_ventas").toDouble();
          dp.efectivo = q.value("total_efectivo").toDouble();
          dp.tarjeta = q.value("total_tarjeta").toDouble();
        }
      };

      DatosPeriodo dpAct;
      consultarPeriodoLocal(fechaI_act, fechaF_act, dpAct);
      datosActual[idLocal] = dpAct;

      DatosPeriodo dpAnt;
      consultarPeriodoLocal(fechaI_ant, fechaF_ant, dpAnt);
      datosAnterior[idLocal] = dpAnt;
    }
  }

  // Calcular comparativas por tienda
  QSet<int> todosIds;
  for (int k : datosActual.keys())
    todosIds.insert(k);
  for (int k : datosAnterior.keys())
    todosIds.insert(k);
  if (idTiendaFiltro > 0)
    todosIds.insert(idTiendaFiltro);

  double totVentasAct = 0.0, totVentasAnt = 0.0;
  int totTicketsAct = 0, totTicketsAnt = 0;
  QJsonArray desgloseArray;

  for (int idT : todosIds) {
    if (idTiendaFiltro > 0 && idT != idTiendaFiltro)
      continue;
    DatosPeriodo act = datosActual.value(idT);
    DatosPeriodo ant = datosAnterior.value(idT);
    QString nomT = nombresTiendas.value(idT, QString("Tienda %1").arg(idT));

    totVentasAct += act.ventas;
    totVentasAnt += ant.ventas;
    totTicketsAct += act.tickets;
    totTicketsAnt += ant.tickets;

    double difEuros = act.ventas - ant.ventas;
    double pctVar = 0.0;
    if (ant.ventas > 0.0) {
      pctVar = (difEuros / ant.ventas) * 100.0;
    }

    QJsonObject tObj;
    tObj["id_tienda"] = idT;
    tObj["tienda"] = nomT;
    tObj["ventas_periodo_actual"] = QString::number(act.ventas, 'f', 2) + " €";
    tObj["tickets_periodo_actual"] = act.tickets;
    tObj["ventas_periodo_anterior_homologo"] =
        QString::number(ant.ventas, 'f', 2) + " €";
    tObj["tickets_periodo_anterior_homologo"] = ant.tickets;
    tObj["diferencia_euros"] =
        (difEuros >= 0 ? "+" : "") + QString::number(difEuros, 'f', 2) + " €";
    tObj["porcentaje_variacion"] =
        (pctVar >= 0 ? "+" : "") + QString::number(pctVar, 'f', 1) + " %";
    tObj["tendencia"] =
        (difEuros > 0 ? "CRECIMIENTO" : (difEuros < 0 ? "DESCENSO" : "IGUAL"));
    desgloseArray.append(tObj);
  }

  double difGlobalEuros = totVentasAct - totVentasAnt;
  double pctGlobalVar =
      (totVentasAnt > 0.0) ? ((difGlobalEuros / totVentasAnt) * 100.0) : 0.0;

  res["periodo_actual"] = QString("%1 al %2").arg(fechaI_act, fechaF_act);
  res["periodo_anterior_homologo"] =
      QString("%1 al %2").arg(fechaI_ant, fechaF_ant);
  res["tienda_solicitada"] = tiendaFiltro;
  res["total_global_actual"] = QString::number(totVentasAct, 'f', 2) + " €";
  res["tickets_global_actual"] = totTicketsAct;
  res["total_global_anterior"] = QString::number(totVentasAnt, 'f', 2) + " €";
  res["tickets_global_anterior"] = totTicketsAnt;
  res["diferencia_global_euros"] = (difGlobalEuros >= 0 ? "+" : "") +
                                   QString::number(difGlobalEuros, 'f', 2) +
                                   " €";
  res["porcentaje_variacion_global"] = (pctGlobalVar >= 0 ? "+" : "") +
                                       QString::number(pctGlobalVar, 'f', 1) +
                                       " %";
  res["tendencia_global"] =
      (difGlobalEuros > 0 ? "CRECIMIENTO"
                          : (difGlobalEuros < 0 ? "DESCENSO" : "IGUAL"));
  res["desglose_por_tienda"] = desgloseArray;
  res["tipo_datos"] = incluirSerieB ? "CONSOLIDADO (Oficial + Serie B)"
                                    : "OFICIAL (Serie A / Ventas Fiscales)";
  res["nota_totales"] =
      incluirSerieB ? "La comparativa incluye ventas oficiales (Serie A) y "
                      "ventas especiales de Serie B en ambos periodos."
                    : "La comparativa considera estrictamente ventas oficiales "
                      "(Serie A / tickets fiscales).";

  return res;
}

/**
 * @brief Analiza el ritmo de ventas y la cobertura de stock para el resto del
 * año o meses indicados.
 */
QJsonObject AsistenteIA::toolPrevisionCoberturaStock(const QJsonObject &args) {
  QJsonObject res;

  QString termino = args.value("producto").toString().trimmed();
  if (termino.isEmpty())
    termino = args.value("fabricante").toString().trimmed();
  if (termino.isEmpty())
    termino = args.value("marca").toString().trimmed();
  if (termino.isEmpty())
    termino = args.value("familia").toString().trimmed();
  if (termino.isEmpty())
    termino = args.value("termino").toString().trimmed();
  if (termino.isEmpty())
    termino = args.value("articulo").toString().trimmed();
  if (termino.isEmpty())
    termino = args.value("codigo").toString().trimmed();

  // Fallback contextual del historial
  if (termino.isEmpty() || termino.contains("previst") ||
      termino.contains("rest") || termino.contains("suficiente") ||
      termino.contains("ano")) {
    for (int i = m_historial.size() - 1; i >= 0; --i) {
      QJsonObject msg = m_historial[i].toObject();
      if (msg.value("role").toString() == "tool") {
        QJsonDocument doc =
            QJsonDocument::fromJson(msg.value("content").toString().toUtf8());
        if (doc.isObject()) {
          QJsonObject tRes = doc.object();
          if (tRes.contains("articulos")) {
            QJsonArray arts = tRes.value("articulos").toArray();
            if (!arts.isEmpty()) {
              termino = arts[0].toObject().value("nombre").toString();
              break;
            }
          }
          if (tRes.contains("productos")) {
            QJsonArray prods = tRes.value("productos").toArray();
            if (!prods.isEmpty()) {
              termino = prods[0].toObject().value("nombre").toString();
              break;
            }
          }
        }
      }
    }
  }

  // Limpiar frases comunes de consulta que el modelo pueda haber arrastrado en
  // el nombre
  static const QStringList frasesRelleno = {
      "por tienda",      "en cada tienda",
      "de cada tienda",  "en todas las tiendas",
      "por cada tienda", "venta media de",
      "venta media",     "unidades de",
      "unidades",        "prevision de",
      "cobertura de",    "prevision",
      "cobertura",       "stock de"};
  for (const QString &fr : frasesRelleno) {
    if (termino.contains(fr, Qt::CaseInsensitive)) {
      termino.replace(fr, "", Qt::CaseInsensitive);
    }
  }
  termino = termino.trimmed();

  // Simplificar si tiene múltiples productos concatenados
  if (termino.contains(" y ")) {
    termino = termino.split(" y ")[0].trimmed();
  }

  if (termino.isEmpty()) {
    res["error"] =
        "No se pudo identificar el producto o fabricante a proyectar.";
    return res;
  }

  QDate hoy = QDate::currentDate();
  int diaDelAno = hoy.dayOfYear();
  double mesesTranscurridos =
      qMax(1.0, diaDelAno / 30.416); // Meses transcurridos en el año actual

  int diasRestantes = (QDate(hoy.year(), 12, 31).dayOfYear() - diaDelAno);
  double mesesRestantes =
      qMax(0.5, diasRestantes / 30.416); // Meses restantes hasta final de año

  if (args.contains("meses_proyeccion") &&
      args.value("meses_proyeccion").toDouble() > 0) {
    mesesRestantes = args.value("meses_proyeccion").toDouble();
  }

  QJsonArray analisisProductos;

  if (QSqlDatabase::contains(SyncManager::CONEXION_NUBE) &&
      QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen()) {
    QSqlDatabase dbNube = QSqlDatabase::database(SyncManager::CONEXION_NUBE);

    // 1. Buscar artículos coincidentes (ordenando por ventas en 2026 para
    // priorizar los productos activos)
    QSqlQuery qArt(dbNube);
    qArt.prepare(
        "SELECT a.cod, a.descripcion, a.pvp, "
        "COALESCE(b.nombre, '') as fabricante, "
        "COALESCE((SELECT SUM(s.stock) FROM stock_tiendas_nube s WHERE s.cod = "
        "a.cod), 0) as stock_total "
        "FROM articulos a "
        "LEFT JOIN fabricantes b ON a.fabricante = b.id "
        "LEFT JOIN familias f ON a.familia = f.id "
        "WHERE a.descripcion LIKE :t1 OR a.cod = :t2 OR b.nombre LIKE :t3 OR "
        "f.descripcion LIKE :t4 "
        "ORDER BY (SELECT COALESCE(SUM(l.cantidad), 0) FROM lineasticket_nube "
        "l WHERE l.cod = a.cod AND l.fecha >= :fInicio) DESC "
        "LIMIT 15");
    qArt.bindValue(":t1", "%" + termino + "%");
    qArt.bindValue(":t2", termino);
    qArt.bindValue(":t3", "%" + termino + "%");
    qArt.bindValue(":t4", "%" + termino + "%");
    qArt.bindValue(":fInicio", QString("%1-01-01").arg(hoy.year()));

    if (qArt.exec()) {
      while (qArt.next()) {
        QString cod = qArt.value("cod").toString();
        QString desc = qArt.value("descripcion").toString();
        double stockTotal = qArt.value("stock_total").toDouble();
        double pvp = qArt.value("pvp").toDouble();

        // 2. Ventas año actual (2026)
        double ventasAnoActual = 0.0;
        QSqlQuery qV26(dbNube);
        qV26.prepare("SELECT COALESCE(SUM(cantidad), 0) FROM lineasticket_nube "
                     "WHERE cod = :cod AND fecha >= :fInicio");
        qV26.bindValue(":cod", cod);
        qV26.bindValue(":fInicio", QString("%1-01-01").arg(hoy.year()));
        if (qV26.exec() && qV26.next()) {
          ventasAnoActual = qV26.value(0).toDouble();
        }

        // 3. Ventas mismo periodo año anterior (Sep-Dic 2025)
        double ventasPeriodoAnoAnterior = 0.0;
        QSqlQuery qV25(dbNube);
        qV25.prepare("SELECT COALESCE(SUM(cantidad), 0) FROM lineasticket_nube "
                     "WHERE cod = :cod AND fecha >= :f1 AND fecha <= :f2");
        qV25.bindValue(":cod", cod);
        qV25.bindValue(":f1", QString("%1-%2-%3")
                                  .arg(hoy.year() - 1)
                                  .arg(hoy.month(), 2, 10, QChar('0'))
                                  .arg(hoy.day(), 2, 10, QChar('0')));
        qV25.bindValue(":f2", QString("%1-12-31").arg(hoy.year() - 1));
        if (qV25.exec() && qV25.next()) {
          ventasPeriodoAnoAnterior = qV25.value(0).toDouble();
        }

        // 4. Desglose de ventas, ritmo mensual y stock por tienda
        QJsonArray desgloseTiendasArray;
        QSqlQuery qStk(dbNube);
        qStk.prepare("SELECT t.id as id_tienda, t.nombre as tienda, "
                     "COALESCE(s.stock, 0) as stock_tienda, "
                     "COALESCE((SELECT SUM(l.cantidad) FROM lineasticket_nube "
                     "l WHERE l.id_tienda = t.id AND l.cod = :cod1 AND l.fecha "
                     ">= :f1), 0) as ventas_tienda "
                     "FROM tiendas t "
                     "LEFT JOIN stock_tiendas_nube s ON s.id_tienda = t.id AND "
                     "s.cod = :cod2 "
                     "ORDER BY t.id ASC");
        qStk.bindValue(":cod1", cod);
        qStk.bindValue(":cod2", cod);
        qStk.bindValue(":f1", QString("%1-01-01").arg(hoy.year()));
        if (qStk.exec()) {
          while (qStk.next()) {
            QJsonObject st;
            st["tienda"] = qStk.value("tienda").toString();
            st["stock"] = qStk.value("stock_tienda").toDouble();
            double vT = qStk.value("ventas_tienda").toDouble();
            st["ventas_ano_actual"] = vT;
            double ritmoT = vT / mesesTranscurridos;
            st["venta_media_mensual"] =
                QString::number(ritmoT, 'f', 1) + " uds/mes";
            desgloseTiendasArray.append(st);
          }
        }

        // Cálculos de previsión y cobertura
        double ritmoMensual = (ventasAnoActual > 0)
                                  ? (ventasAnoActual / mesesTranscurridos)
                                  : (ventasPeriodoAnoAnterior / 4.0);
        double demandaEstimadaRestoAno = ritmoMensual * mesesRestantes;
        double mesesCobertura = (ritmoMensual > 0.05)
                                    ? (stockTotal / ritmoMensual)
                                    : (stockTotal > 0 ? 99.0 : 0.0);
        double balance = stockTotal - demandaEstimadaRestoAno;

        QJsonObject item;
        item["codigo"] = cod;
        item["producto"] = desc;
        item["pvp"] = QString::number(pvp, 'f', 2) + " €";
        item["stock_actual_total"] = stockTotal;
        item["venta_media_mensual_global"] =
            QString::number(ritmoMensual, 'f', 1) + " uds/mes";
        item["desglose_por_tienda"] = desgloseTiendasArray;
        item["ventas_ano_actual"] = ventasAnoActual;
        item["ventas_mismo_periodo_ano_anterior"] = ventasPeriodoAnoAnterior;
        item["ritmo_ventas_mensual_medio"] =
            QString::number(ritmoMensual, 'f', 1) + " uds/mes";
        item["demanda_prevista_resto_ano"] =
            QString::number(demandaEstimadaRestoAno, 'f', 1) + " uds";
        item["meses_cobertura_con_stock_actual"] =
            QString::number(mesesCobertura, 'f', 1) + " meses";

        if (stockTotal == 0) {
          item["diagnostico"] =
              "❌ SIN STOCK (Agotado). Se requiere pedido a proveedor.";
          item["hay_suficiente"] = false;
        } else if (balance >= 0) {
          item["diagnostico"] =
              QString("✅ SÍ HAY SUFICIENTE STOCK (Sobra un margen estimado de "
                      "%1 uds, cobertura de %2 meses).")
                  .arg(QString::number(balance, 'f', 0))
                  .arg(QString::number(mesesCobertura, 'f', 1));
          item["hay_suficiente"] = true;
        } else {
          item["diagnostico"] =
              QString(
                  "⚠️ STOCK INSUFICIENTE. Se prevé rotura en aprox. %1 meses. "
                  "Faltan ~%2 unidades para cubrir hasta fin de año.")
                  .arg(QString::number(mesesCobertura, 'f', 1))
                  .arg(QString::number(-balance, 'f', 0));
          item["hay_suficiente"] = false;
        }

        analisisProductos.append(item);
      }
    }
  } else {
    QSqlDatabase dbLocal = obtenerBaseDatos();
    if (dbLocal.isOpen()) {
      QSqlQuery qArt(dbLocal);
      qArt.prepare(
          "SELECT a.cod, a.descripcion, a.pvp, "
          "COALESCE(b.nombre, '') as fabricante, "
          "COALESCE(s.stock, 0) as stock_total "
          "FROM articulos a "
          "LEFT JOIN fabricantes b ON a.fabricante = b.id "
          "LEFT JOIN familias f ON a.familia = f.id "
          "LEFT JOIN stock s ON s.cod = a.cod "
          "WHERE a.descripcion LIKE :t1 OR a.cod = :t2 OR b.nombre LIKE :t3 OR "
          "f.descripcion LIKE :t4 "
          "ORDER BY (SELECT COALESCE(SUM(l.cantidad), 0) FROM lineasticket l "
          "WHERE l.cod = a.cod AND l.fecha >= :fInicio) DESC "
          "LIMIT 15");
      qArt.bindValue(":t1", "%" + termino + "%");
      qArt.bindValue(":t2", termino);
      qArt.bindValue(":t3", "%" + termino + "%");
      qArt.bindValue(":t4", "%" + termino + "%");
      qArt.bindValue(":fInicio", QString("%1-01-01").arg(hoy.year()));

      if (qArt.exec()) {
        while (qArt.next()) {
          QString cod = qArt.value("cod").toString();
          QString desc = qArt.value("descripcion").toString();
          double stockTotal = qArt.value("stock_total").toDouble();
          double pvp = qArt.value("pvp").toDouble();

          double ventasAnoActual = 0.0;
          QSqlQuery qV(dbLocal);
          qV.prepare("SELECT COALESCE(SUM(cantidad), 0) FROM lineasticket "
                     "WHERE cod = :cod AND fecha >= :fInicio");
          qV.bindValue(":cod", cod);
          qV.bindValue(":fInicio", QString("%1-01-01").arg(hoy.year()));
          if (qV.exec() && qV.next()) {
            ventasAnoActual = qV.value(0).toDouble();
          }

          double ritmoMensual = (ventasAnoActual > 0)
                                    ? (ventasAnoActual / mesesTranscurridos)
                                    : 0.0;
          double demandaEstimadaRestoAno = ritmoMensual * mesesRestantes;
          double mesesCobertura = (ritmoMensual > 0.05)
                                      ? (stockTotal / ritmoMensual)
                                      : (stockTotal > 0 ? 99.0 : 0.0);
          double balance = stockTotal - demandaEstimadaRestoAno;

          QJsonObject item;
          item["codigo"] = cod;
          item["producto"] = desc;
          item["pvp"] = QString::number(pvp, 'f', 2) + " €";
          item["stock_actual_total"] = stockTotal;
          item["ventas_ano_actual"] = ventasAnoActual;
          item["ritmo_ventas_mensual_medio"] =
              QString::number(ritmoMensual, 'f', 1) + " uds/mes";
          item["demanda_prevista_resto_ano"] =
              QString::number(demandaEstimadaRestoAno, 'f', 1) + " uds";
          item["meses_cobertura_con_stock_actual"] =
              QString::number(mesesCobertura, 'f', 1) + " meses";

          if (stockTotal == 0) {
            item["diagnostico"] = "❌ SIN STOCK (Agotado).";
            item["hay_suficiente"] = false;
          } else if (balance >= 0) {
            item["diagnostico"] =
                QString("✅ SÍ HAY SUFICIENTE STOCK (Sobra un margen estimado "
                        "de %1 uds, cobertura de %2 meses).")
                    .arg(QString::number(balance, 'f', 0))
                    .arg(QString::number(mesesCobertura, 'f', 1));
            item["hay_suficiente"] = true;
          } else {
            item["diagnostico"] =
                QString("⚠️ STOCK INSUFICIENTE. Se prevé rotura en aprox. %1 "
                        "meses. Faltan ~%2 unidades.")
                    .arg(QString::number(mesesCobertura, 'f', 1))
                    .arg(QString::number(-balance, 'f', 0));
            item["hay_suficiente"] = false;
          }

          analisisProductos.append(item);
        }
      }
    }
  }

  res["termino_analizado"] = termino;
  res["fecha_actual"] = hoy.toString("yyyy-MM-dd");
  res["meses_restantes_ano"] = QString::number(mesesRestantes, 'f', 1);
  res["productos_analizados"] = analisisProductos;
  res["total_productos"] = analisisProductos.size();
  return res;
}

/**
 * @brief Estructura interna para representar segmentos de una consulta SQL,
 *        diferenciando código ejecutable de literales de texto o
 * identificadores.
 */
struct SqlSegmento {
  QString texto;
  bool esLiteral; // true si es literal ('cadena', "cadena") o identificador
                  // (`tabla`)
};

/**
 * @brief Divide una consulta SQL en segmentos diferenciando literales de cadena
 * del código ejecutable. Detecta y rechaza tajantemente comentarios SQL
 * (bloques slash-asterisco, --, #) o sentencias múltiples (;).
 * @param sql Cadena SQL a procesar.
 * @param segmentos Salida con los fragmentos clasificados.
 * @param errorDetalle Salida con la descripción del motivo de rechazo en caso
 * de infracción de seguridad.
 * @return true si la consulta no contiene comentarios ni múltiples sentencias y
 * los literales cierran bien; false si es rechazada.
 */
static bool segmentarYValidarLexicoSql(const QString &sql,
                                       QList<SqlSegmento> &segmentos,
                                       QString &errorDetalle) {
  segmentos.clear();
  errorDetalle.clear();

  const int len = sql.length();
  if (len == 0) {
    errorDetalle = "Consulta SQL vacía.";
    return false;
  }

  enum Estado { Normal, EnComillaSimple, EnComillaDoble, EnBacktick };
  Estado estado = Normal;
  QString bufferActual;

  for (int i = 0; i < len;) {
    const QChar c = sql.at(i);

    if (estado == Normal) {
      // 1. Detección y rechazo inmediato de comentarios SQL fuera de cadenas
      if (c == '/' && i + 1 < len && sql.at(i + 1) == '*') {
        errorDetalle = "Seguridad: No se permiten comentarios SQL (/* ... */) "
                       "en consultas generadas.";
        return false;
      }
      if (c == '-' && i + 1 < len && sql.at(i + 1) == '-') {
        errorDetalle = "Seguridad: No se permiten comentarios SQL (--) en "
                       "consultas generadas.";
        return false;
      }
      if (c == '#') {
        errorDetalle = "Seguridad: No se permiten comentarios SQL (#) en "
                       "consultas generadas.";
        return false;
      }

      // 2. Detección y rechazo de múltiples sentencias (punto y coma fuera de
      // cadenas)
      if (c == ';') {
        // Comprobar si solo quedan espacios en blanco hasta el final
        bool soloEspacios = true;
        for (int j = i + 1; j < len; ++j) {
          if (!sql.at(j).isSpace()) {
            soloEspacios = false;
            break;
          }
        }
        if (!soloEspacios) {
          errorDetalle = "Seguridad: No se permiten múltiples sentencias SQL "
                         "en una sola consulta.";
          return false;
        }
        // Si solo quedan espacios, permitimos el punto y coma final omitiéndolo
        // del ejecutable
        i++;
        continue;
      }

      // 3. Apertura de literales o delimitadores
      if (c == '\'') {
        if (!bufferActual.isEmpty()) {
          segmentos.append({bufferActual, false});
          bufferActual.clear();
        }
        bufferActual += c;
        estado = EnComillaSimple;
        i++;
      } else if (c == '"') {
        if (!bufferActual.isEmpty()) {
          segmentos.append({bufferActual, false});
          bufferActual.clear();
        }
        bufferActual += c;
        estado = EnComillaDoble;
        i++;
      } else if (c == '`') {
        if (!bufferActual.isEmpty()) {
          segmentos.append({bufferActual, false});
          bufferActual.clear();
        }
        bufferActual += c;
        estado = EnBacktick;
        i++;
      } else {
        bufferActual += c;
        i++;
      }
    } else if (estado == EnComillaSimple) {
      bufferActual += c;
      // Escapes tipo \'
      if (c == '\\' && i + 1 < len) {
        bufferActual += sql.at(i + 1);
        i += 2;
        continue;
      }
      // Escapes tipo '' (comilla simple doblada estándar SQL)
      if (c == '\'') {
        if (i + 1 < len && sql.at(i + 1) == '\'') {
          bufferActual += sql.at(i + 1);
          i += 2;
          continue;
        }
        // Cierre de la comilla simple
        segmentos.append({bufferActual, true});
        bufferActual.clear();
        estado = Normal;
      }
      i++;
    } else if (estado == EnComillaDoble) {
      bufferActual += c;
      // Escapes tipo \"
      if (c == '\\' && i + 1 < len) {
        bufferActual += sql.at(i + 1);
        i += 2;
        continue;
      }
      // Escapes tipo "" (comilla doble doblada)
      if (c == '"') {
        if (i + 1 < len && sql.at(i + 1) == '"') {
          bufferActual += sql.at(i + 1);
          i += 2;
          continue;
        }
        // Cierre de comilla doble
        segmentos.append({bufferActual, true});
        bufferActual.clear();
        estado = Normal;
      }
      i++;
    } else if (estado == EnBacktick) {
      bufferActual += c;
      // Escapes tipo `` (backtick doblado)
      if (c == '`') {
        if (i + 1 < len && sql.at(i + 1) == '`') {
          bufferActual += sql.at(i + 1);
          i += 2;
          continue;
        }
        // Cierre de backtick
        segmentos.append({bufferActual, true});
        bufferActual.clear();
        estado = Normal;
      }
      i++;
    }
  }

  if (estado != Normal) {
    errorDetalle = "Seguridad: Literal de cadena o identificador sin cerrar en "
                   "la consulta SQL.";
    return false;
  }

  if (!bufferActual.isEmpty()) {
    segmentos.append({bufferActual, false});
  }

  return true;
}

/**
 * @brief Validador de seguridad semántico y léxico de consultas SQL para
 * AsistenteIA. Garantiza que la sentencia sea exclusivamente de solo lectura
 * (SELECT/WITH), sin instrucciones DML/DDL, sin llamadas a stored procedures,
 * sin exportaciones de ficheros, y sin acceso a credenciales confidenciales de
 * usuarios.
 * @param sql Cadena SQL a validar.
 * @param errorDetalle Salida con la explicación del rechazo si no supera el
 * análisis.
 * @return true si la consulta es segura; false si es rechazada.
 */
static bool validarSeguridadConsultaSql(const QString &sql,
                                        QString &errorDetalle) {
  QList<SqlSegmento> segmentos;
  if (!segmentarYValidarLexicoSql(sql, segmentos, errorDetalle)) {
    return false;
  }

  // Extraer todos los tokens léxicos (palabras clave / identificadores)
  // exclusivamente fuera de literales
  QStringList tokens;
  QRegularExpression rxTokens("\\b[A-Za-z_][A-Za-z0-9_]*\\b");

  for (const SqlSegmento &seg : segmentos) {
    if (!seg.esLiteral) {
      QRegularExpressionMatchIterator it = rxTokens.globalMatch(seg.texto);
      while (it.hasNext()) {
        tokens.append(it.next().captured(0).toUpper());
      }
    }
  }

  if (tokens.isEmpty()) {
    errorDetalle = "Seguridad: No se encontraron instrucciones SQL válidas en "
                   "la consulta.";
    return false;
  }

  // 1. Regla de inicio: Solo se admiten SELECT o WITH (Common Table
  // Expressions)
  const QString primerToken = tokens.first();
  if (primerToken != "SELECT" && primerToken != "WITH") {
    errorDetalle =
        QString("Seguridad: Solo se permiten consultas SQL de solo lectura "
                "(SELECT / WITH). La instrucción inicia con '%1'.")
            .arg(primerToken);
    return false;
  }

  if (primerToken == "WITH" && !tokens.contains("SELECT")) {
    errorDetalle = "Seguridad: Las expresiones de tabla común (WITH) deben "
                   "culminar en una sentencia SELECT.";
    return false;
  }

  // 2. Denylist exhaustivo de instrucciones de modificación, DDL, llamadas y
  // funciones peligrosas
  static const QSet<QString> tokensProhibidos = {
      // DML (Modificación de datos)
      "INSERT", "UPDATE", "DELETE", "REPLACE", "TRUNCATE", "MERGE", "UPSERT",
      // DDL (Definición y alteración de esquema)
      "CREATE", "ALTER", "DROP", "RENAME",
      // Control de acceso y administración del servidor
      "GRANT", "REVOKE", "KILL", "SHUTDOWN", "RESET", "PURGE", "FLUSH",
      "INSTALL", "UNINSTALL", "RESTART",
      // Control de transacciones y variables de sesión (evitar manipular
      // transacciones o safe-modes)
      "SET", "START", "COMMIT", "ROLLBACK", "SAVEPOINT", "LOCK", "UNLOCK",
      // Ejecución procedural y de bajo nivel (HANDLER burla optimizador, CALL
      // ejecuta procedimientos con DML/DDL)
      "CALL", "EXECUTE", "PREPARE", "DEALLOCATE", "DO", "HANDLER",
      // I/O de ficheros y exportaciones (INTO bloquea SELECT ... INTO OUTFILE /
      // DUMPFILE / @var)
      "OUTFILE", "DUMPFILE", "LOAD_FILE", "LOAD", "INTO",
      // DoS y funciones de sistema
      "SLEEP", "BENCHMARK", "SYSTEM_USER", "SESSION_USER",
      // Cambio de base de datos activa
      "USE"};

  for (const QString &tok : tokens) {
    if (tokensProhibidos.contains(tok)) {
      errorDetalle = QString("Seguridad: La consulta contiene una instrucción "
                             "o función no permitida ('%1').")
                         .arg(tok);
      return false;
    }
  }

  // 3. Prohibir acceso a tablas de configuración y credenciales del sistema
  static const QSet<QString> tablasProhibidas = {"CONFIG_NUBE", "CONFIGLOCAL",
                                                 "TIENDAS"};
  for (const QString &tok : tokens) {
    if (tablasProhibidas.contains(tok)) {
      errorDetalle = QString("Seguridad: No se permite consultar la tabla de "
                             "configuración o credenciales '%1'.")
                         .arg(tok);
      return false;
    }
  }

  // 4. Prohibir acceso directo a credenciales, contraseñas o hashes de la tabla
  // usuarios
  if (tokens.contains("USUARIOS")) {
    if (sql.contains('*')) {
      errorDetalle = "Seguridad: No se permite usar comodín '*' sobre la tabla "
                     "de usuarios. Seleccione únicamente campos no sensibles "
                     "(ej: nombre, rol).";
      return false;
    }
    static const QSet<QString> colsSensibles = {"CLAVE", "SALT", "PASSWORD",
                                                "PASS", "HASH"};
    for (const QString &tok : tokens) {
      if (colsSensibles.contains(tok)) {
        errorDetalle = "Seguridad: No se permite consultar campos de "
                       "credenciales o autenticación de usuarios.";
        return false;
      }
    }
  }

  return true;
}

/**
 * @brief Ejecuta una consulta SQL SELECT generada por la IA con blindaje
 * multicapa de seguridad:
 *        - Análisis léxico y rechazo de comentarios/sentencias múltiples.
 *        - Denegación estricta de palabras clave peligrosas por tokenización.
 *        - Reescritura contextual de alias fuera de literales de cadena.
 *        - Doble validación previa a la ejecución.
 *        - Transacción de solo lectura (START TRANSACTION READ ONLY) y timeout
 * a nivel de motor SQL.
 *        - Enmascaramiento de datos sensibles en el resultado.
 */
QJsonObject AsistenteIA::toolEjecutarConsultaSql(const QJsonObject &args) {
  QJsonObject res;

  // Validación de seguridad estricta: solo el Administrador (rol 0) puede
  // ejecutar consultas SQL
  if (!conf || conf->getRol() != 0) {
    res["error"] = "Permiso denegado: Solo el Administrador (rol 0) tiene "
                   "autorización para ejecutar consultas SQL directas.";
    return res;
  }

  QString queryStr = args.value("query").toString().trimmed();
  if (queryStr.isEmpty())
    queryStr = args.value("sql").toString().trimmed();
  if (queryStr.isEmpty())
    queryStr = args.value("consulta").toString().trimmed();

  if (queryStr.isEmpty()) {
    res["error"] = "Consulta SQL vacía";
    return res;
  }

  // 1. CAPA 1: Validación de seguridad inicial estricta sobre la consulta
  // recibida
  QString errValidacionInicial;
  if (!validarSeguridadConsultaSql(queryStr, errValidacionInicial)) {
    res["error"] = errValidacionInicial;
    return res;
  }

  // 2. Conexión a la base de datos (nube preferente si disponible, o local)
  QSqlDatabase db;
  if (QSqlDatabase::contains(SyncManager::CONEXION_NUBE) &&
      QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen()) {
    db = QSqlDatabase::database(SyncManager::CONEXION_NUBE);
  } else {
    db = obtenerBaseDatos();
  }

  if (!db.isOpen()) {
    res["error"] = "No hay conexión a la base de datos disponible.";
    return res;
  }

  // 3. CAPA 2: Reescritura segura de alias respetando literales de cadena
  // Se divide la consulta para aplicar reemplazos ÚNICAMENTE en fragmentos de
  // código SQL
  QList<SqlSegmento> segmentos;
  QString errSegmentacion;
  if (!segmentarYValidarLexicoSql(queryStr, segmentos, errSegmentacion)) {
    res["error"] = errSegmentacion;
    return res;
  }

  QString queryAjustada;
  for (const SqlSegmento &seg : segmentos) {
    if (seg.esLiteral) {
      // Los literales ('texto', "texto", `identificador`) se conservan 100%
      // intactos
      queryAjustada += seg.texto;
    } else {
      QString codigo = seg.texto;

      // Reemplazo de alias genéricos comunes
      codigo.replace(
          QRegularExpression("\\bmarca\\b",
                             QRegularExpression::CaseInsensitiveOption),
          "fabricante");
      codigo.replace(
          QRegularExpression("\\bcliente_nombre\\b",
                             QRegularExpression::CaseInsensitiveOption),
          "cliente");
      codigo.replace(
          QRegularExpression("\\bfecha_venta\\b",
                             QRegularExpression::CaseInsensitiveOption),
          "fecha");
      codigo.replace(
          QRegularExpression("\\bimporte_total\\b",
                             QRegularExpression::CaseInsensitiveOption),
          "total");

      // Mapeos en tablas de compras y facturación
      codigo.replace(
          QRegularExpression("\\bid_proveedor\\b",
                             QRegularExpression::CaseInsensitiveOption),
          "idProveedor");
      codigo.replace(
          QRegularExpression("\\bfecha_factura\\b",
                             QRegularExpression::CaseInsensitiveOption),
          "fechaFactura");
      codigo.replace(
          QRegularExpression("\\bfecha_pedido\\b",
                             QRegularExpression::CaseInsensitiveOption),
          "fechaPedido");
      codigo.replace(
          QRegularExpression("\\bnumero_factura\\b",
                             QRegularExpression::CaseInsensitiveOption),
          "nFactura");
      codigo.replace(
          QRegularExpression("\\bnum_factura\\b",
                             QRegularExpression::CaseInsensitiveOption),
          "nFactura");
      codigo.replace(
          QRegularExpression("\\bnumero_documento\\b",
                             QRegularExpression::CaseInsensitiveOption),
          "nDocumento");
      codigo.replace(
          QRegularExpression("\\bnum_documento\\b",
                             QRegularExpression::CaseInsensitiveOption),
          "nDocumento");
      codigo.replace(
          QRegularExpression("\\btotal_base\\b",
                             QRegularExpression::CaseInsensitiveOption),
          "totalBase");
      codigo.replace(
          QRegularExpression("\\btotal_iva\\b",
                             QRegularExpression::CaseInsensitiveOption),
          "totalIva");
      codigo.replace(
          QRegularExpression("\\btotal_re\\b",
                             QRegularExpression::CaseInsensitiveOption),
          "totalRe");

      // Correcciones en articulos y lineaspedido (cod y descripcion)
      codigo.replace(
          QRegularExpression("\\b(articulos|lineaspedido|lotes|salidagenero|"
                             "salidagenero_tmp)\\.codigo\\b",
                             QRegularExpression::CaseInsensitiveOption),
          "\\1.cod");
      codigo.replace(
          QRegularExpression("\\b(articulos|lineaspedido)\\.id_articulo\\b",
                             QRegularExpression::CaseInsensitiveOption),
          "\\1.cod");
      codigo.replace(
          QRegularExpression("\\b(articulos|lineaspedido)\\.nombre\\b",
                             QRegularExpression::CaseInsensitiveOption),
          "\\1.descripcion");
      codigo.replace(
          QRegularExpression("\\b(articulos|lineaspedido)\\.nombre_producto\\b",
                             QRegularExpression::CaseInsensitiveOption),
          "\\1.descripcion");
      codigo.replace(
          QRegularExpression("\\b(a|lp)\\.codigo\\b",
                             QRegularExpression::CaseInsensitiveOption),
          "\\1.cod");
      codigo.replace(
          QRegularExpression("\\b(a|lp)\\.id_articulo\\b",
                             QRegularExpression::CaseInsensitiveOption),
          "\\1.cod");
      codigo.replace(
          QRegularExpression("\\b(a|lp)\\.nombre\\b",
                             QRegularExpression::CaseInsensitiveOption),
          "\\1.descripcion");
      codigo.replace(
          QRegularExpression("\\ba\\.id\\b",
                             QRegularExpression::CaseInsensitiveOption),
          "a.cod");
      codigo.replace(
          QRegularExpression("\\barticulos\\.id\\b",
                             QRegularExpression::CaseInsensitiveOption),
          "articulos.cod");
      codigo.replace(
          QRegularExpression("\\blineaspedido\\.nFactura\\b",
                             QRegularExpression::CaseInsensitiveOption),
          "lineaspedido.nDocumento");
      codigo.replace(
          QRegularExpression("\\blp\\.nFactura\\b",
                             QRegularExpression::CaseInsensitiveOption),
          "lp.nDocumento");

      queryAjustada += codigo;
    }
  }

  // Corrección genérica si no tienen prefijo de tabla cuando se consulta
  // articulos o lineaspedido
  if (queryAjustada.contains("articulos", Qt::CaseInsensitive) ||
      queryAjustada.contains("lineaspedido", Qt::CaseInsensitive)) {
    // Realizar solo fuera de literales
    QList<SqlSegmento> segsArt;
    if (segmentarYValidarLexicoSql(queryAjustada, segsArt, errSegmentacion)) {
      queryAjustada.clear();
      for (const SqlSegmento &seg : segsArt) {
        if (seg.esLiteral) {
          queryAjustada += seg.texto;
        } else {
          QString codArt = seg.texto;
          codArt.replace(
              QRegularExpression("\\bcodigo\\b",
                                 QRegularExpression::CaseInsensitiveOption),
              "cod");
          codArt.replace(
              QRegularExpression("\\bnombre_producto\\b",
                                 QRegularExpression::CaseInsensitiveOption),
              "descripcion");
          queryAjustada += codArt;
        }
      }
    }
  }

  // Corrección de consultas donde el LLM filtra familia por texto en vez de su
  // ID numérico
  queryAjustada.replace(
      QRegularExpression("\\b(articulos\\.|a\\.)?familia\\s*LIKE\\s*'([^']+)'",
                         QRegularExpression::CaseInsensitiveOption),
      "articulos.familia IN (SELECT id FROM familias WHERE descripcion LIKE "
      "'\\2')");
  queryAjustada.replace(
      QRegularExpression("\\b(articulos\\.|a\\.)?familia\\s*=\\s*'([^']+)'",
                         QRegularExpression::CaseInsensitiveOption),
      "articulos.familia IN (SELECT id FROM familias WHERE descripcion LIKE "
      "'%\\2%')");

  // Corrección de consultas donde el LLM filtra fabricante/marca por texto en
  // vez de su ID numérico
  queryAjustada.replace(
      QRegularExpression(
          "\\b(articulos\\.|a\\.)?fabricante\\s*LIKE\\s*'([^']+)'",
          QRegularExpression::CaseInsensitiveOption),
      "articulos.fabricante IN (SELECT id FROM fabricantes WHERE nombre LIKE "
      "'\\2')");
  queryAjustada.replace(
      QRegularExpression("\\b(articulos\\.|a\\.)?fabricante\\s*=\\s*'([^']+)'",
                         QRegularExpression::CaseInsensitiveOption),
      "articulos.fabricante IN (SELECT id FROM fabricantes WHERE nombre LIKE "
      "'%\\2%')");

  // Corrección de consultas donde el LLM filtra proveedor en articulos
  QString tablaLineasProv =
      (db.databaseName().contains("nube", Qt::CaseInsensitive))
          ? "lineaspedido_nube"
          : "lineaspedido";
  queryAjustada.replace(
      QRegularExpression(
          "\\b(articulos\\.|a\\.)?proveedor\\s*LIKE\\s*'([^']+)'",
          QRegularExpression::CaseInsensitiveOption),
      QString(
          "articulos.cod IN (SELECT lp.cod FROM %1 lp JOIN proveedores prov ON "
          "lp.idProveedor = prov.idProveedor WHERE prov.nombre LIKE '\\2')")
          .arg(tablaLineasProv));
  queryAjustada.replace(
      QRegularExpression("\\b(articulos\\.|a\\.)?proveedor\\s*=\\s*'([^']+)'",
                         QRegularExpression::CaseInsensitiveOption),
      QString(
          "articulos.cod IN (SELECT lp.cod FROM %1 lp JOIN proveedores prov ON "
          "lp.idProveedor = prov.idProveedor WHERE prov.nombre LIKE '%\\2%')")
          .arg(tablaLineasProv));

  // 4. CAPA 3: Doble validación obligatoria sobre la consulta transformada
  QString errSegundaValidacion;
  if (!validarSeguridadConsultaSql(queryAjustada, errSegundaValidacion)) {
    res["error"] =
        "Error de seguridad tras reescritura: " + errSegundaValidacion;
    res["sql_descartado"] = queryAjustada;
    return res;
  }

  // 5. Garantizar o limitar cláusula LIMIT para evitar respuestas masivas o
  // desbordamientos de memoria
  QList<SqlSegmento> segsLimit;
  bool tieneLimitEnCodigo = false;
  if (segmentarYValidarLexicoSql(queryAjustada, segsLimit, errSegmentacion)) {
    for (const SqlSegmento &s : segsLimit) {
      if (!s.esLiteral &&
          s.texto.contains(QRegularExpression(
              "\\bLIMIT\\b", QRegularExpression::CaseInsensitiveOption))) {
        tieneLimitEnCodigo = true;
        break;
      }
    }
  }

  if (tieneLimitEnCodigo) {
    // Acotar límites excesivos fuera de literales
    QRegularExpression rxLimit("\\bLIMIT\\s+(\\d+)(?:\\s*,\\s*(\\d+))?\\b",
                               QRegularExpression::CaseInsensitiveOption);
    QRegularExpressionMatch mLimit = rxLimit.match(queryAjustada);
    if (mLimit.hasMatch()) {
      long long nFilas = mLimit.captured(2).isEmpty()
                             ? mLimit.captured(1).toLongLong()
                             : mLimit.captured(2).toLongLong();
      if (nFilas > 500) {
        if (mLimit.captured(2).isEmpty()) {
          queryAjustada.replace(rxLimit, "LIMIT 500");
        } else {
          queryAjustada.replace(
              rxLimit, QString("LIMIT %1, 500").arg(mLimit.captured(1)));
        }
      }
    }
  } else {
    queryAjustada += " LIMIT 50";
  }

  // 6. CAPA 4: Transacción de solo lectura y timeout a nivel de motor de base
  // de datos Estructura RAII para garantizar el ROLLBACK incondicional en
  // cualquier ruta de salida
  struct TxReadOnlyGuard {
    QSqlDatabase db;
    bool activa;
    TxReadOnlyGuard(const QSqlDatabase &database, bool act)
        : db(database), activa(act) {}
    ~TxReadOnlyGuard() {
      if (activa && db.isOpen()) {
        QSqlQuery qRollback(db);
        qRollback.exec("ROLLBACK");
      }
    }
  };

  // Establecer tiempo máximo de ejecución en MariaDB/MySQL (10 segundos) para
  // evitar bloqueos por consultas pesadas
  QSqlQuery qTimeout(db);
  qTimeout.exec("SET max_statement_time = 10");

  // Iniciar transacción de solo lectura a nivel del servidor de base de datos
  QSqlQuery qTx(db);
  bool txIniciada = qTx.exec("START TRANSACTION READ ONLY");
  if (!txIniciada) {
    qTx.exec("SET TRANSACTION READ ONLY");
    txIniciada = qTx.exec("START TRANSACTION");
  }

  TxReadOnlyGuard txGuard(db, txIniciada);

  // Ejecutar la consulta validada
  QSqlQuery q(db);
  if (!q.exec(queryAjustada)) {
    res["error"] = "Error SQL: " + q.lastError().text();
    res["sql_ejecutado"] = queryAjustada;
    return res;
  }

  QSqlRecord rec = q.record();
  int colCount = rec.count();
  QJsonArray filasArray;

  while (q.next()) {
    QJsonObject fila;
    for (int i = 0; i < colCount; ++i) {
      QString colName = rec.fieldName(i);
      QString colNameLower = colName.toLower();

      // 7. CAPA 5: Enmascaramiento de campos sensibles por si se utilizó SELECT
      // *
      if (colNameLower == "clave" || colNameLower == "salt" ||
          colNameLower == "password" || colNameLower == "pin" ||
          colNameLower == "token") {
        fila[colName] = "***PROTEGIDO***";
        continue;
      }

      QVariant val = q.value(i);
      if (val.isNull()) {
        fila[colName] = QJsonValue::Null;
      } else if (val.typeId() == QMetaType::Int ||
                 val.typeId() == QMetaType::LongLong) {
        fila[colName] = val.toLongLong();
      } else if (val.typeId() == QMetaType::Double ||
                 val.typeId() == QMetaType::Float) {
        fila[colName] = QString::number(val.toDouble(), 'f', 2);
      } else {
        fila[colName] = val.toString();
      }
    }
    filasArray.append(fila);
  }

  res["sql_ejecutado"] = queryAjustada;
  res["filas_obtenidas"] = filasArray.size();
  res["resultados"] = filasArray;
  return res;
}

/**
 * @brief Consulta lotes y fechas de caducidad de productos específicos o
 * próximos a caducar.
 */
/**
 * @brief Consulta lotes y fechas de caducidad de productos específicos o
 * próximos a caducar (optimizado para nube).
 */
QJsonObject AsistenteIA::toolConsultarCaducidades(const QJsonObject &args) {
  // Validación defensiva de permisos para caducidades o artículos
  if (conf && conf->permisos() && !conf->permisos()->tiene("caducidades") &&
      !conf->permisos()->tiene("articulos")) {
    QJsonObject res;
    res["error"] = "Permiso denegado: El usuario activo no tiene autorización "
                   "para consultar caducidades de artículos.";
    return res;
  }

  QString producto = args.value("producto").toString().trimmed();
  if (producto.isEmpty())
    producto = args.value("articulo").toString().trimmed();
  if (producto.isEmpty())
    producto = args.value("query").toString().trimmed();
  if (producto.isEmpty())
    producto = args.value("nombre").toString().trimmed();
  if (producto.isEmpty())
    producto = args.value("termino").toString().trimmed();

  // Fallback contextual: si viene vacío o conversacional, recuperar el producto
  // del historial
  if (producto.isEmpty() || producto.contains("caduc") ||
      producto.contains("cuando") || producto.contains("lote")) {
    for (int i = m_historial.size() - 1; i >= 0; --i) {
      QJsonObject msg = m_historial[i].toObject();
      if (msg.value("role").toString() == "tool") {
        QJsonDocument doc =
            QJsonDocument::fromJson(msg.value("content").toString().toUtf8());
        if (doc.isObject()) {
          QJsonObject tRes = doc.object();
          if (tRes.contains("articulos")) {
            QJsonArray arts = tRes.value("articulos").toArray();
            if (!arts.isEmpty()) {
              producto = arts[0].toObject().value("nombre").toString();
              break;
            }
          }
          if (tRes.contains("productos")) {
            QJsonArray prods = tRes.value("productos").toArray();
            if (!prods.isEmpty()) {
              producto = prods[0].toObject().value("nombre").toString();
              break;
            }
          }
          if (tRes.contains("articulo_consultado")) {
            producto = tRes.value("articulo_consultado").toString();
            break;
          }
        }
      } else if (msg.value("role").toString() == "user") {
        QString uTxt = msg.value("content").toString();
        if (uTxt.contains("Pilogastril", Qt::CaseInsensitive)) {
          producto = "Pilogastril";
          break;
        }
        if (uTxt.contains("Colestia", Qt::CaseInsensitive)) {
          producto = "Colestia";
          break;
        }
        if (uTxt.contains("Madurit", Qt::CaseInsensitive)) {
          producto = "Madurit";
          break;
        }
      }
    }
  }

  int diasLimite = args.value("dias_limite").toInt(365);
  if (diasLimite <= 0)
    diasLimite = 365;

  QString tiendaFiltro = args.value("tienda").toString().trimmed();
  if (tiendaFiltro.isEmpty())
    tiendaFiltro = args.value("store").toString().trimmed();
  if (tiendaFiltro.isEmpty())
    tiendaFiltro = "todas";

  int idTiendaFiltro = resolverIdTiendaFiltro(tiendaFiltro);

  QJsonObject res;
  QJsonArray lotesArray;
  QDate hoy = QDate::currentDate();
  bool consultadoNube = false;

  // 1. Si la nube está disponible, consultar stock_tiendas_nube directamente
  if (QSqlDatabase::contains(SyncManager::CONEXION_NUBE) &&
      QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen()) {
    QSqlDatabase dbNube = QSqlDatabase::database(SyncManager::CONEXION_NUBE);
    QSqlQuery q(dbNube);
    QString sql;

    if (!producto.isEmpty()) {
      sql = "SELECT s.id_tienda, COALESCE(t.nombre, CONCAT('Tienda ', "
            "s.id_tienda)) AS nombre_tienda, "
            "s.cod, a.descripcion, s.lote, DATE_FORMAT(s.fecha, '%Y-%m-%d') as "
            "fecha_str, s.cantidad "
            "FROM stock_tiendas_nube s "
            "LEFT JOIN articulos a ON s.cod = a.cod "
            "LEFT JOIN tiendas t ON s.id_tienda = t.id "
            "WHERE (a.descripcion LIKE :p OR s.cod = :p2) ";
      if (idTiendaFiltro > 0)
        sql += QString("AND s.id_tienda = %1 ").arg(idTiendaFiltro);
      sql += "ORDER BY s.fecha ASC LIMIT 35";
      q.prepare(sql);
      q.bindValue(":p", "%" + producto + "%");
      q.bindValue(":p2", producto);
    } else {
      sql = "SELECT s.id_tienda, COALESCE(t.nombre, CONCAT('Tienda ', "
            "s.id_tienda)) AS nombre_tienda, "
            "s.cod, a.descripcion, s.lote, DATE_FORMAT(s.fecha, '%Y-%m-%d') as "
            "fecha_str, s.cantidad "
            "FROM stock_tiendas_nube s "
            "LEFT JOIN articulos a ON s.cod = a.cod "
            "LEFT JOIN tiendas t ON s.id_tienda = t.id "
            "WHERE s.fecha != '2000-01-01' AND s.fecha IS NOT NULL AND s.fecha "
            "<= DATE_ADD(CURDATE(), INTERVAL :dias DAY) AND s.cantidad > 0 ";
      if (idTiendaFiltro > 0)
        sql += QString("AND s.id_tienda = %1 ").arg(idTiendaFiltro);
      sql += "ORDER BY s.fecha ASC LIMIT 35";
      q.prepare(sql);
      q.bindValue(":dias", diasLimite);
    }

    if (q.exec()) {
      consultadoNube = true;
      while (q.next()) {
        QJsonObject item;
        item["tienda"] = q.value("nombre_tienda").toString();
        item["codigo"] = q.value("cod").toString();
        item["producto"] = q.value("descripcion").toString();
        item["lote"] = q.value("lote").toString().isEmpty()
                           ? "Lote General"
                           : q.value("lote").toString();

        QString fStr = q.value("fecha_str").toString();
        item["fecha_caducidad"] = fStr;

        double cant = q.value("cantidad").toDouble();
        item["unidades_stock"] = cant;

        QDate fCad = QDate::fromString(fStr, "yyyy-MM-dd");
        if (fCad.isValid() && fStr != "2000-01-01") {
          qint64 diasFaltan = hoy.daysTo(fCad);
          item["dias_restantes"] = diasFaltan;
          if (diasFaltan < 0) {
            item["estado"] =
                QString("CADUCADO (hace %1 días)").arg(-diasFaltan);
          } else if (diasFaltan <= 60) {
            item["estado"] =
                QString("⚠️ CADUCIDAD INMINENTE (%1 días)").arg(diasFaltan);
          } else if (diasFaltan <= 180) {
            item["estado"] =
                QString("Próximo a caducar (%1 meses)")
                    .arg(QString::number(diasFaltan / 30.0, 'f', 1));
          } else {
            item["estado"] =
                QString("Vigente (%1 meses)")
                    .arg(QString::number(diasFaltan / 30.0, 'f', 1));
          }
        } else {
          item["estado"] = "Sin fecha de lote específica";
        }

        lotesArray.append(item);
      }
    }
  }

  if (!consultadoNube) {
    QStringList conexiones = resolverConexiones(tiendaFiltro);

    for (const QString &connName : conexiones) {
      if (!QSqlDatabase::contains(connName) ||
          !QSqlDatabase::database(connName).isOpen()) {
        continue;
      }

      QSqlDatabase db = QSqlDatabase::database(connName);
      QSqlQuery q(db);
      QString sql;

      if (!producto.isEmpty()) {
        sql = "SELECT l.id, l.ean, a.descripcion, l.lote, DATE_FORMAT(l.fecha, "
              "'%Y-%m-%d') as fecha_str, l.cantidad "
              "FROM lotes l "
              "LEFT JOIN articulos a ON l.ean = a.cod "
              "WHERE (a.descripcion LIKE :p OR l.ean = :p2) "
              "ORDER BY l.fecha ASC LIMIT 30";
        q.prepare(sql);
        q.bindValue(":p", "%" + producto + "%");
        q.bindValue(":p2", producto);
      } else {
        sql = "SELECT l.id, l.ean, a.descripcion, l.lote, DATE_FORMAT(l.fecha, "
              "'%Y-%m-%d') as fecha_str, l.cantidad "
              "FROM lotes l "
              "LEFT JOIN articulos a ON l.ean = a.cod "
              "WHERE l.fecha <= DATE_ADD(CURDATE(), INTERVAL :dias DAY) AND "
              "l.cantidad > 0 "
              "ORDER BY l.fecha ASC LIMIT 30";
        q.prepare(sql);
        q.bindValue(":dias", diasLimite);
      }

      if (q.exec()) {
        while (q.next()) {
          QJsonObject item;
          item["tienda"] = (connName == "DB" ||
                            (conf && connName == conf->getConexionLocal()))
                               ? "Tienda Local"
                               : connName;
          item["codigo"] = q.value("ean").toString();
          item["producto"] = q.value("descripcion").toString();
          item["lote"] = q.value("lote").toString().isEmpty()
                             ? "Lote General"
                             : q.value("lote").toString();

          QString fStr = q.value("fecha_str").toString();
          item["fecha_caducidad"] = fStr;

          double cant = q.value("cantidad").toDouble();
          item["unidades_stock"] = cant;

          QDate fCad = QDate::fromString(fStr, "yyyy-MM-dd");
          if (fCad.isValid() && fStr != "2000-01-01") {
            qint64 diasFaltan = hoy.daysTo(fCad);
            item["dias_restantes"] = diasFaltan;
            if (diasFaltan < 0) {
              item["estado"] =
                  QString("CADUCADO (hace %1 días)").arg(-diasFaltan);
            } else if (diasFaltan <= 60) {
              item["estado"] =
                  QString("⚠️ CADUCIDAD INMINENTE (%1 días)").arg(diasFaltan);
            } else if (diasFaltan <= 180) {
              item["estado"] =
                  QString("Próximo a caducar (%1 meses)")
                      .arg(QString::number(diasFaltan / 30.0, 'f', 1));
            } else {
              item["estado"] =
                  QString("Vigente (%1 meses)")
                      .arg(QString::number(diasFaltan / 30.0, 'f', 1));
            }
          } else {
            item["estado"] = "Sin fecha de lote específica";
          }

          lotesArray.append(item);
        }
      }
    }
  }

  if (lotesArray.isEmpty() && !producto.isEmpty()) {
    res["mensaje"] = QString("El producto '%1' existe en el catálogo pero "
                             "actualmente no tiene lotes con fecha de "
                             "caducidad registrados o su stock en lotes es 0.")
                         .arg(producto);
  }

  res["producto_consultado"] = producto;
  res["total_lotes_encontrados"] = lotesArray.size();
  res["lotes"] = lotesArray;
  return res;
}

/**
 * @brief Consulta el historial de proveedores, precios de costo, descuentos y
 * compras de un producto.
 */
QJsonObject
AsistenteIA::toolConsultarComprasProveedor(const QJsonObject &args) {
  QJsonObject res;

  // Validación de permisos de acceso a datos de compras y proveedores
  if (conf && conf->permisos() && !conf->permisos()->tiene("proveedores")) {
    res["error"] = "Permiso denegado: El usuario activo no tiene autorización "
                   "para consultar datos o compras de proveedores.";
    return res;
  }

  QString prod = args.value("producto").toString().trimmed();
  if (prod.isEmpty())
    prod = args.value("articulo").toString().trimmed();
  if (prod.isEmpty())
    prod = args.value("termino").toString().trimmed();
  if (prod.isEmpty())
    prod = args.value("codigo").toString().trimmed();
  if (prod.isEmpty())
    prod = args.value("ean").toString().trimmed();
  if (prod.isEmpty())
    prod = args.value("query").toString().trimmed();

  QString prov = args.value("proveedor").toString().trimmed();

  bool buscarMargenesBajos = args.value("margenes_bajos").toBool(false) ||
                             args.value("margen_bajo").toBool(false) ||
                             prod.contains("margen", Qt::CaseInsensitive) ||
                             prod.contains("rentabil", Qt::CaseInsensitive);

  // Recuperación contextual si el usuario no repitió el nombre del producto
  if (prod.isEmpty() && prov.isEmpty() && !buscarMargenesBajos) {
    for (int i = m_historial.size() - 1; i >= 0; --i) {
      QJsonObject msg = m_historial.at(i).toObject();
      QString content = msg.value("content").toString();
      if (content.contains("margen", Qt::CaseInsensitive)) {
        buscarMargenesBajos = true;
        break;
      }
      if (content.contains("Barrita proteica", Qt::CaseInsensitive)) {
        prod = "Barrita proteica";
        break;
      }
      if (content.contains("Pilogastril", Qt::CaseInsensitive)) {
        prod = "Pilogastril";
        break;
      }
      if (content.contains("Colestia", Qt::CaseInsensitive)) {
        prod = "Colestia";
        break;
      }
      if (content.contains("Curcurina", Qt::CaseInsensitive)) {
        prod = "Curcurina";
        break;
      }
      if (content.contains("Nutri Sport", Qt::CaseInsensitive)) {
        prod = "Nutri Sport";
        break;
      }
      if (content.contains("Nova Diet", Qt::CaseInsensitive)) {
        prod = "Nova Diet";
        break;
      }
      if (content.contains("Santiveri", Qt::CaseInsensitive)) {
        prod = "Santiveri";
        break;
      }
      if (content.contains("Soria", Qt::CaseInsensitive)) {
        prod = "Soria";
        break;
      }
    }
  }

  QSqlDatabase db;
  bool esNube = false;
  if (QSqlDatabase::contains(SyncManager::CONEXION_NUBE) &&
      QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen()) {
    db = QSqlDatabase::database(SyncManager::CONEXION_NUBE);
    esNube = true;
  } else {
    db = obtenerBaseDatos();
  }

  if (!db.isOpen()) {
    res["error"] = "Base de datos no disponible";
    return res;
  }

  // 1. Detección automática de productos con márgenes comerciales más bajos
  if (buscarMargenesBajos || (prod.isEmpty() && prov.isEmpty())) {
    QJsonArray margenesArray;
    QSqlQuery qM(db);
    QString sqlM;
    if (esNube) {
      sqlM =
          "SELECT a.cod, a.descripcion, a.precio_compra, a.pvp, "
          "ROUND(((a.pvp - a.precio_compra) / a.pvp) * 100, 1) as margen_pct, "
          "COALESCE(b.nombre, 'Sin Fabricante') as fabricante, "
          "COALESCE((SELECT SUM(s.stock) FROM stock_tiendas_nube s WHERE s.cod "
          "= a.cod), 0) as stock_total "
          "FROM articulos a "
          "LEFT JOIN fabricantes b ON a.fabricante = b.id "
          "WHERE a.precio_compra > 0 AND a.pvp > a.precio_compra ";
      if (!prod.isEmpty() && !prod.contains("margen", Qt::CaseInsensitive)) {
        sqlM += "AND (a.descripcion LIKE :p1 OR b.nombre LIKE :p2) ";
      }
      sqlM += "ORDER BY margen_pct ASC LIMIT 15";
    } else {
      sqlM =
          "SELECT a.cod, a.descripcion, a.precio_compra, a.pvp, "
          "ROUND(((a.pvp - a.precio_compra) / a.pvp) * 100, 1) as margen_pct, "
          "COALESCE(b.nombre, 'Sin Fabricante') as fabricante, "
          "COALESCE(s.stock, 0) as stock_total "
          "FROM articulos a "
          "LEFT JOIN fabricantes b ON a.fabricante = b.id "
          "LEFT JOIN stock s ON s.cod = a.cod "
          "WHERE a.precio_compra > 0 AND a.pvp > a.precio_compra ";
      if (!prod.isEmpty() && !prod.contains("margen", Qt::CaseInsensitive)) {
        sqlM += "AND (a.descripcion LIKE :p1 OR b.nombre LIKE :p2) ";
      }
      sqlM += "ORDER BY margen_pct ASC LIMIT 15";
    }
    qM.prepare(sqlM);
    if (!prod.isEmpty() && !prod.contains("margen", Qt::CaseInsensitive)) {
      qM.bindValue(":p1", "%" + prod + "%");
      qM.bindValue(":p2", "%" + prod + "%");
    }
    if (qM.exec()) {
      int pos = 1;
      while (qM.next()) {
        QJsonObject item;
        item["posicion"] = pos++;
        item["codigo"] = qM.value("cod").toString();
        item["producto"] = qM.value("descripcion").toString();
        item["fabricante"] = qM.value("fabricante").toString();
        if (conf && conf->permisos() &&
            conf->permisos()->tiene("articulos.coste")) {
          item["precio_compra"] =
              QString::number(qM.value("precio_compra").toDouble(), 'f', 2) +
              " €";
          item["margen_comercial_porcentaje"] =
              QString::number(qM.value("margen_pct").toDouble(), 'f', 1) + " %";
        }
        item["pvp"] =
            QString::number(qM.value("pvp").toDouble(), 'f', 2) + " €";
        item["stock_actual"] = qM.value("stock_total").toDouble();
        margenesArray.append(item);
      }
    }

    res["tipo_resultado"] = "productos_con_menor_margen_comercial";
    res["total_productos"] = margenesArray.size();
    res["productos_margen_bajo"] = margenesArray;
    return res;
  }

  int limite = args.value("limite").toInt();
  if (limite <= 0)
    limite = args.value("limit").toInt();
  if (esPeticionDeUnSoloRegistro(obtenerUltimoTextoUsuario(), args)) {
    limite = 1;
  } else if (limite <= 0 || limite > 50) {
    limite = 15;
  }

  QJsonArray comprasArray;
  QSqlQuery q(db);
  QString sql;
  if (esNube) {
    sql = "SELECT lp.cod, lp.descripcion, lp.idProveedor, COALESCE(pr.nombre, "
          "'Sin Proveedor') AS proveedor, "
          "lp.costo AS precio_costo, lp.descuento1 AS descuento, "
          "COALESCE(DATE_FORMAT(lp.fc, '%Y-%m-%d'), DATE_FORMAT(p.fechaPedido, "
          "'%Y-%m-%d'), '') AS fecha_compra, "
          "lp.nDocumento, p.nFactura, "
          "COALESCE(t.nombre, CONCAT('Tienda ', lp.id_tienda)) AS tienda "
          "FROM lineaspedido_nube lp "
          "LEFT JOIN pedidos_nube p ON lp.id_tienda = p.id_tienda AND "
          "lp.nDocumento = p.npedido "
          "LEFT JOIN proveedores pr ON lp.idProveedor = pr.idProveedor "
          "LEFT JOIN tiendas t ON lp.id_tienda = t.id "
          "WHERE 1=1 ";
    if (!prod.isEmpty())
      sql += "AND (lp.descripcion LIKE :p1 OR lp.cod = :p2) ";
    if (!prov.isEmpty())
      sql += "AND (pr.nombre LIKE :pr1 OR lp.idProveedor = :pr2) ";
    sql += QString("ORDER BY lp.id_local DESC LIMIT %1").arg(limite);
  } else {
    sql = "SELECT lp.cod, lp.descripcion, lp.idProveedor, COALESCE(p.nombre, "
          "'Sin Proveedor') AS proveedor, "
          "lp.precioCosto AS precio_costo, lp.descuento, "
          "COALESCE(DATE_FORMAT(lp.fechaCaducidad, '%Y-%m-%d'), "
          "lp.fechaCaducidad, '') AS fecha_compra, 'Local' AS tienda "
          "FROM lineaspedido lp "
          "LEFT JOIN proveedores p ON lp.idProveedor = p.idProveedor "
          "WHERE 1=1 ";
    if (!prod.isEmpty())
      sql += "AND (lp.descripcion LIKE :p1 OR lp.cod = :p2) ";
    if (!prov.isEmpty())
      sql += "AND (p.nombre LIKE :pr1 OR p.idProveedor = :pr2) ";
    sql += QString("ORDER BY lp.id DESC LIMIT %1").arg(limite);
  }

  q.prepare(sql);
  if (!prod.isEmpty()) {
    q.bindValue(":p1", "%" + prod + "%");
    q.bindValue(":p2", prod);
  }
  if (!prov.isEmpty()) {
    q.bindValue(":pr1", "%" + prov + "%");
    q.bindValue(":pr2", prov.toInt());
  }

  if (q.exec()) {
    while (q.next()) {
      QJsonObject item;
      item["codigo"] = q.value("cod").toString();
      item["producto"] = q.value("descripcion").toString();
      item["id_proveedor"] = q.value("idProveedor").toInt();
      item["proveedor"] = q.value("proveedor").toString();
      if (conf && conf->permisos() &&
          conf->permisos()->tiene("articulos.coste")) {
        item["precio_compra_costo"] =
            QString::number(q.value("precio_costo").toDouble(), 'f', 2) + " €";
        item["descuento_porcentaje"] =
            QString::number(q.value("descuento").toDouble(), 'f', 1) + " %";
      }
      item["fecha_compra"] = q.value("fecha_compra").toString();
      item["tienda"] = q.value("tienda").toString();
      comprasArray.append(item);
    }
  }

  // Si no hay pedidos registrados en lineaspedido, consultar precio_compra en
  // maestro articulos
  if (comprasArray.isEmpty() && !prod.isEmpty()) {
    QSqlQuery qArt(db);
    qArt.prepare("SELECT a.cod, a.descripcion, a.precio_compra, a.pvp, "
                 "COALESCE(p.nombre, 'Sin asignar') AS proveedor "
                 "FROM articulos a "
                 "LEFT JOIN proveedores p ON a.fabricante = p.idProveedor "
                 "WHERE a.descripcion LIKE :p1 OR a.cod = :p2 LIMIT 5");
    qArt.bindValue(":p1", "%" + prod + "%");
    qArt.bindValue(":p2", prod);
    if (qArt.exec()) {
      while (qArt.next()) {
        QJsonObject item;
        item["codigo"] = qArt.value("cod").toString();
        item["producto"] = qArt.value("descripcion").toString();
        item["proveedor"] = qArt.value("proveedor").toString();
        if (conf && conf->permisos() &&
            conf->permisos()->tiene("articulos.coste")) {
          item["precio_compra_costo"] =
              QString::number(qArt.value("precio_compra").toDouble(), 'f', 2) +
              " €";
        }
        item["pvp"] =
            QString::number(qArt.value("pvp").toDouble(), 'f', 2) + " €";
        comprasArray.append(item);
      }
    }
  }

  res["tipo_resultado"] = "compras_a_proveedores";
  res["producto_consultado"] = prod;
  res["total_registros"] = comprasArray.size();
  res["historial_compras"] = comprasArray;
  return res;
}

/**
 * @brief Obtiene el ranking o desglose de facturación por horas del día (horas
 * punta / pico).
 */
QJsonObject AsistenteIA::toolFacturacionPorHoras(const QJsonObject &args) {
  QJsonObject res;
  int limite = args.value("limite").toInt();
  if (limite <= 0)
    limite = args.value("limit").toInt(3);
  if (limite <= 0 || limite > 24)
    limite = 3;

  QDate hoy = QDate::currentDate();
  int ano = args.value("ano").toInt();
  if (ano <= 0)
    ano = args.value("year").toInt();

  // 1. Extraer año si venía en el historial de usuario
  if (ano <= 0 && args.value("fecha_inicio").toString().isEmpty()) {
    static const QRegularExpression regAno("\\b(20[123]\\d)\\b");
    for (int idx = m_historial.size() - 1; idx >= 0; --idx) {
      QJsonObject msgObj = m_historial[idx].toObject();
      if (msgObj.value("role").toString() == "user") {
        QString txt = msgObj.value("content").toString().toLower();
        if (txt.contains("este año") || txt.contains("año actual")) {
          ano = hoy.year();
          break;
        }
        QRegularExpressionMatch mUser = regAno.match(txt);
        if (mUser.hasMatch()) {
          ano = mUser.captured(1).toInt();
          break;
        }
      }
    }
  }

  QString fechaI = args.value("fecha_inicio").toString().trimmed();
  QString fechaF = args.value("fecha_fin").toString().trimmed();
  if (ano > 2000) {
    if (fechaI.isEmpty())
      fechaI = QString("%1-01-01").arg(ano);
    if (fechaF.isEmpty())
      fechaF = QString("%1-12-31").arg(ano);
  }

  // Normalizar hora_inicio y hora_fin (acepta "11", 11, "11:00", "11:30:00")
  auto normalizarHora = [](const QJsonValue &val, bool esFin) -> QString {
    if (val.isUndefined() || val.isNull())
      return QString();
    QString s = val.isDouble() ? QString::number(val.toInt())
                               : val.toString().trimmed();
    if (s.isEmpty())
      return QString();
    s.replace('.', ':');
    static const QRegularExpression regH("^(\\d{1,2})(?::(\\d{1,2}))?(?::(\\d{1,2}))?$");
    QRegularExpressionMatch m = regH.match(s);
    if (!m.hasMatch())
      return QString();
    int hh = qBound(0, m.captured(1).toInt(), 23);
    int mm = m.captured(2).isEmpty() ? (esFin ? 59 : 0)
                                     : qBound(0, m.captured(2).toInt(), 59);
    int ss = m.captured(3).isEmpty() ? (esFin ? 59 : 0)
                                     : qBound(0, m.captured(3).toInt(), 59);
    return QString("%1:%2:%3")
        .arg(hh, 2, 10, QChar('0'))
        .arg(mm, 2, 10, QChar('0'))
        .arg(ss, 2, 10, QChar('0'));
  };

  QString horaI = normalizarHora(args.value("hora_inicio"), false);
  if (horaI.isEmpty())
    horaI = normalizarHora(args.value("desde_hora"), false);
  QString horaF = normalizarHora(args.value("hora_fin"), true);
  if (horaF.isEmpty())
    horaF = normalizarHora(args.value("hasta_hora"), true);

  const QString userText = obtenerUltimoTextoUsuario();
  // Respaldo: extraer hora de inicio del texto si no la envió el modelo
  if (horaI.isEmpty()) {
    static const QRegularExpression regDesdeHora(
        "(?:a partir de las|desde las|despues de las|después de las)\\s+"
        "(\\d{1,2})(?::(\\d{2}))?");
    QRegularExpressionMatch mH = regDesdeHora.match(userText);
    if (mH.hasMatch()) {
      int hh = qBound(0, mH.captured(1).toInt(), 23);
      int mm = mH.captured(2).isEmpty() ? 0 : qBound(0, mH.captured(2).toInt(), 59);
      horaI = QString("%1:%2:00")
                  .arg(hh, 2, 10, QChar('0'))
                  .arg(mm, 2, 10, QChar('0'));
    }
  }

  QString tiendaFiltro = args.value("tienda").toString().trimmed();
  if (tiendaFiltro.isEmpty())
    tiendaFiltro = "todas";

  int idTiendaFiltro = resolverIdTiendaFiltro(tiendaFiltro);

  QSqlDatabase db;
  bool esNube = false;
  if (QSqlDatabase::contains(SyncManager::CONEXION_NUBE) &&
      QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen()) {
    db = QSqlDatabase::database(SyncManager::CONEXION_NUBE);
    esNube = true;
  } else {
    db = obtenerBaseDatos();
  }

  if (!db.isOpen()) {
    res["error"] = "Base de datos no disponible";
    return res;
  }

  QString agruparPor = args.value("agrupar_por").toString().trimmed().toLower();
  if (agruparPor.isEmpty())
    agruparPor = args.value("tipo").toString().trimmed().toLower();
  if (agruparPor.isEmpty())
    agruparPor = args.value("criterio").toString().trimmed().toLower();

  bool incluirProductos = args.value("incluir_productos").toBool(false) ||
                          agruparPor.contains("prod") ||
                          agruparPor.contains("art") ||
                          (!horaI.isEmpty() &&
                           (userText.contains("producto") ||
                            userText.contains("articul") ||
                            userText.contains("artícul") ||
                            userText.contains("que se ha vendido") ||
                            userText.contains("qué se ha vendido")));

  bool esMensual = !incluirProductos &&
                   (agruparPor.contains("mes") || agruparPor.contains("mensual"));
  bool esDiasSemana = !incluirProductos && !esMensual &&
                      (agruparPor.contains("dia") ||
                       agruparPor.contains("semana"));

  // Rama 0: Productos vendidos en una franja horaria concreta
  if (incluirProductos) {
    if (fechaI.isEmpty() && fechaF.isEmpty() && ano <= 0) {
      fechaI = hoy.toString("yyyy-MM-dd");
      fechaF = fechaI;
    }
    int limProd = args.value("limite").toInt();
    if (limProd <= 0)
      limProd = args.value("limit").toInt(30);
    if (limProd <= 0 || limProd > 100)
      limProd = 30;

    QJsonArray productosArray;
    QSqlQuery qP(db);
    QString sqlP;
    if (esNube) {
      sqlP = "SELECT l.cod, l.descripcion, "
             "COALESCE(SUM(l.cantidad), 0) AS total_unidades, "
             "ROUND(COALESCE(SUM(l.totallinea), 0), 2) AS total_facturado, "
             "GROUP_CONCAT(DISTINCT COALESCE(ti.nombre, CONCAT('Tienda ', "
             "l.id_tienda)) ORDER BY ti.nombre SEPARATOR ', ') AS tiendas "
             "FROM lineasticket_nube l "
             "LEFT JOIN tiendas ti ON l.id_tienda = ti.id "
             "WHERE l.nticket NOT LIKE 'B%' ";
      if (idTiendaFiltro > 0)
        sqlP += QString("AND l.id_tienda = %1 ").arg(idTiendaFiltro);
      if (!fechaI.isEmpty())
        sqlP += "AND l.fecha >= :f1 ";
      if (!fechaF.isEmpty())
        sqlP += "AND l.fecha <= :f2 ";
      if (!horaI.isEmpty())
        sqlP += "AND l.hora >= :h1 ";
      if (!horaF.isEmpty())
        sqlP += "AND l.hora <= :h2 ";
      sqlP += "GROUP BY l.cod, l.descripcion "
              "ORDER BY total_unidades DESC, total_facturado DESC LIMIT :limite";
    } else {
      sqlP = "SELECT l.cod, l.descripcion, "
             "COALESCE(SUM(l.cantidad), 0) AS total_unidades, "
             "ROUND(COALESCE(SUM(l.totallinea), 0), 2) AS total_facturado, "
             "'Tienda Local' AS tiendas "
             "FROM lineasticket l "
             "WHERE l.nticket NOT LIKE 'B%' ";
      if (!fechaI.isEmpty())
        sqlP += "AND l.fecha >= :f1 ";
      if (!fechaF.isEmpty())
        sqlP += "AND l.fecha <= :f2 ";
      if (!horaI.isEmpty())
        sqlP += "AND l.hora >= :h1 ";
      if (!horaF.isEmpty())
        sqlP += "AND l.hora <= :h2 ";
      sqlP += "GROUP BY l.cod, l.descripcion "
              "ORDER BY total_unidades DESC, total_facturado DESC LIMIT :limite";
    }

    qP.prepare(sqlP);
    if (!fechaI.isEmpty())
      qP.bindValue(":f1", fechaI);
    if (!fechaF.isEmpty())
      qP.bindValue(":f2", fechaF);
    if (!horaI.isEmpty())
      qP.bindValue(":h1", horaI);
    if (!horaF.isEmpty())
      qP.bindValue(":h2", horaF);
    qP.bindValue(":limite", limProd);

    double totalUnidades = 0.0;
    double totalImporte = 0.0;
    if (qP.exec()) {
      int pos = 1;
      while (qP.next()) {
        double uds = qP.value("total_unidades").toDouble();
        double imp = qP.value("total_facturado").toDouble();
        totalUnidades += uds;
        totalImporte += imp;

        QJsonObject pObj;
        pObj["posicion"] = pos++;
        pObj["codigo"] = qP.value("cod").toString().trimmed();
        pObj["producto"] = qP.value("descripcion").toString().trimmed();
        pObj["unidades_vendidas"] = uds;
        pObj["total_facturado"] = QString::number(imp, 'f', 2) + " €";
        pObj["tiendas"] = qP.value("tiendas").toString();
        productosArray.append(pObj);
      }
    }

    res["tipo_resultado"] = "productos_vendidos_por_franja_horaria";
    res["tienda_consultada"] = tiendaFiltro;
    res["fecha_inicio"] = fechaI;
    res["fecha_fin"] = fechaF;
    if (!horaI.isEmpty())
      res["hora_inicio"] = horaI;
    if (!horaF.isEmpty())
      res["hora_fin"] = horaF;
    res["total_productos_distintos"] = productosArray.size();
    res["total_unidades_mostradas"] = totalUnidades;
    res["total_facturado_mostrado"] = QString::number(totalImporte, 'f', 2) + " €";
    res["productos_vendidos"] = productosArray;
    return res;
  }

  // Rama 1: Agrupación Mensual (Evolución de tickets, medias diarias y
  // facturación por mes)
  if (esMensual) {
    QJsonArray mesesArray;
    QSqlQuery q(db);
    QString sql;
    if (esNube) {
      sql = "SELECT DATE_FORMAT(fecha, '%Y-%m') AS periodo_mes, "
            "COUNT(DISTINCT CONCAT(id_tienda, '_', ticket)) AS total_tickets, "
            "COUNT(DISTINCT fecha) AS dias_con_ventas, "
            "ROUND(COUNT(DISTINCT CONCAT(id_tienda, '_', ticket)) / "
            "NULLIF(COUNT(DISTINCT fecha), 0), 1) AS promedio_tickets_dia, "
            "ROUND(SUM(total), 2) AS total_facturado, "
            "ROUND(AVG(total), 2) AS ticket_medio "
            "FROM tickets_nube "
            "WHERE 1=1 ";
      if (idTiendaFiltro > 0)
        sql += QString("AND id_tienda = %1 ").arg(idTiendaFiltro);
      if (!fechaI.isEmpty())
        sql += "AND fecha >= :f1 ";
      if (!fechaF.isEmpty())
        sql += "AND fecha <= :f2 ";
      sql += "GROUP BY DATE_FORMAT(fecha, '%Y-%m') ORDER BY periodo_mes DESC "
             "LIMIT :limite";
    } else {
      sql = "SELECT DATE_FORMAT(fecha, '%Y-%m') AS periodo_mes, "
            "COUNT(DISTINCT ticket) AS total_tickets, "
            "COUNT(DISTINCT fecha) AS dias_con_ventas, "
            "ROUND(COUNT(DISTINCT ticket) / NULLIF(COUNT(DISTINCT fecha), 0), "
            "1) AS promedio_tickets_dia, "
            "ROUND(SUM(total), 2) AS total_facturado, "
            "ROUND(AVG(total), 2) AS ticket_medio "
            "FROM tickets "
            "WHERE 1=1 ";
      if (!fechaI.isEmpty())
        sql += "AND fecha >= :f1 ";
      if (!fechaF.isEmpty())
        sql += "AND fecha <= :f2 ";
      sql += "GROUP BY DATE_FORMAT(fecha, '%Y-%m') ORDER BY periodo_mes DESC "
             "LIMIT :limite";
    }
    q.prepare(sql);
    if (!fechaI.isEmpty())
      q.bindValue(":f1", fechaI);
    if (!fechaF.isEmpty())
      q.bindValue(":f2", fechaF);
    q.bindValue(":limite", limite);

    if (q.exec()) {
      int pos = 1;
      while (q.next()) {
        QJsonObject mObj;
        mObj["posicion"] = pos++;
        mObj["mes"] = q.value("periodo_mes").toString();
        mObj["total_facturado"] =
            QString::number(q.value("total_facturado").toDouble(), 'f', 2) +
            " €";
        mObj["total_tickets"] = q.value("total_tickets").toInt();
        mObj["dias_con_ventas"] = q.value("dias_con_ventas").toInt();
        mObj["promedio_tickets_por_dia"] =
            q.value("promedio_tickets_dia").toDouble();
        mObj["importe_medio_ticket"] =
            QString::number(q.value("ticket_medio").toDouble(), 'f', 2) + " €";
        mesesArray.append(mObj);
      }
    }
    res["tipo_resultado"] = "evolucion_mensual_tickets_y_ventas";
    res["tienda_consultada"] = tiendaFiltro;
    res["periodo"] = QString("Del %1 al %2")
                         .arg(!fechaI.isEmpty() ? fechaI : "inicio",
                              !fechaF.isEmpty() ? fechaF : "fin");
    res["total_meses_devueltos"] = mesesArray.size();
    res["meses"] = mesesArray;
    return res;
  }

  // Rama 2: Agrupación por Día de la Semana
  if (esDiasSemana) {
    QJsonArray diasArray;
    QSqlQuery q(db);
    QString sql;
    if (esNube) {
      sql = "SELECT DAYOFWEEK(fecha) AS num_dia, "
            "CASE DAYOFWEEK(fecha) "
            "  WHEN 1 THEN 'Domingo' "
            "  WHEN 2 THEN 'Lunes' "
            "  WHEN 3 THEN 'Martes' "
            "  WHEN 4 THEN 'Miércoles' "
            "  WHEN 5 THEN 'Jueves' "
            "  WHEN 6 THEN 'Viernes' "
            "  WHEN 7 THEN 'Sábado' "
            "END AS dia_semana, "
            "COUNT(DISTINCT CONCAT(id_tienda, '_', ticket)) AS total_tickets, "
            "COUNT(DISTINCT fecha) AS dias_con_ventas, "
            "ROUND(COUNT(DISTINCT CONCAT(id_tienda, '_', ticket)) / "
            "NULLIF(COUNT(DISTINCT fecha), 0), 1) AS promedio_tickets_dia, "
            "ROUND(SUM(total), 2) AS total_facturado, "
            "ROUND(SUM(total) / NULLIF(COUNT(DISTINCT fecha), 0), 2) AS "
            "promedio_facturado_dia, "
            "ROUND(AVG(total), 2) AS ticket_medio "
            "FROM tickets_nube "
            "WHERE 1=1 ";
      if (idTiendaFiltro > 0)
        sql += QString("AND id_tienda = %1 ").arg(idTiendaFiltro);
      if (!fechaI.isEmpty())
        sql += "AND fecha >= :f1 ";
      if (!fechaF.isEmpty())
        sql += "AND fecha <= :f2 ";
      sql += "GROUP BY DAYOFWEEK(fecha) ORDER BY total_facturado DESC";
    } else {
      sql = "SELECT DAYOFWEEK(fecha) AS num_dia, "
            "CASE DAYOFWEEK(fecha) "
            "  WHEN 1 THEN 'Domingo' "
            "  WHEN 2 THEN 'Lunes' "
            "  WHEN 3 THEN 'Martes' "
            "  WHEN 4 THEN 'Miércoles' "
            "  WHEN 5 THEN 'Jueves' "
            "  WHEN 6 THEN 'Viernes' "
            "  WHEN 7 THEN 'Sábado' "
            "END AS dia_semana, "
            "COUNT(DISTINCT ticket) AS total_tickets, "
            "COUNT(DISTINCT fecha) AS dias_con_ventas, "
            "ROUND(COUNT(DISTINCT ticket) / NULLIF(COUNT(DISTINCT fecha), 0), "
            "1) AS promedio_tickets_dia, "
            "ROUND(SUM(total), 2) AS total_facturado, "
            "ROUND(SUM(total) / NULLIF(COUNT(DISTINCT fecha), 0), 2) AS "
            "promedio_facturado_dia, "
            "ROUND(AVG(total), 2) AS ticket_medio "
            "FROM tickets "
            "WHERE 1=1 ";
      if (!fechaI.isEmpty())
        sql += "AND fecha >= :f1 ";
      if (!fechaF.isEmpty())
        sql += "AND fecha <= :f2 ";
      sql += "GROUP BY DAYOFWEEK(fecha) ORDER BY total_facturado DESC";
    }
    q.prepare(sql);
    if (!fechaI.isEmpty())
      q.bindValue(":f1", fechaI);
    if (!fechaF.isEmpty())
      q.bindValue(":f2", fechaF);

    if (q.exec()) {
      int pos = 1;
      while (q.next()) {
        QJsonObject dObj;
        dObj["posicion"] = pos++;
        dObj["dia_semana"] = q.value("dia_semana").toString();
        dObj["total_facturado"] =
            QString::number(q.value("total_facturado").toDouble(), 'f', 2) +
            " €";
        dObj["total_tickets"] = q.value("total_tickets").toInt();
        dObj["dias_analizados"] = q.value("dias_con_ventas").toInt();
        dObj["promedio_tickets_por_dia"] =
            q.value("promedio_tickets_dia").toDouble();
        dObj["promedio_facturado_por_dia"] =
            QString::number(q.value("promedio_facturado_dia").toDouble(), 'f',
                            2) +
            " €";
        dObj["ticket_medio"] =
            QString::number(q.value("ticket_medio").toDouble(), 'f', 2) + " €";
        diasArray.append(dObj);
      }
    }

    if (esNube && idTiendaFiltro == 0) {
      QSqlQuery qT(db);
      QString sqlT = "SELECT t.id_tienda, COALESCE(ti.nombre, CONCAT('Tienda "
                     "', t.id_tienda)) AS nombre_tienda, "
                     "CASE DAYOFWEEK(t.fecha) "
                     "  WHEN 1 THEN 'Domingo' "
                     "  WHEN 2 THEN 'Lunes' "
                     "  WHEN 3 THEN 'Martes' "
                     "  WHEN 4 THEN 'Miércoles' "
                     "  WHEN 5 THEN 'Jueves' "
                     "  WHEN 6 THEN 'Viernes' "
                     "  WHEN 7 THEN 'Sábado' "
                     "END AS dia_semana, "
                     "COUNT(DISTINCT t.ticket) AS total_tickets, "
                     "ROUND(SUM(t.total), 2) AS total_facturado "
                     "FROM tickets_nube t "
                     "LEFT JOIN tiendas ti ON t.id_tienda = ti.id "
                     "WHERE 1=1 ";
      if (!fechaI.isEmpty())
        sqlT += "AND t.fecha >= :f1 ";
      if (!fechaF.isEmpty())
        sqlT += "AND t.fecha <= :f2 ";
      sqlT += "GROUP BY t.id_tienda, DAYOFWEEK(t.fecha) "
              "ORDER BY t.id_tienda ASC, total_facturado DESC";
      qT.prepare(sqlT);
      if (!fechaI.isEmpty())
        qT.bindValue(":f1", fechaI);
      if (!fechaF.isEmpty())
        qT.bindValue(":f2", fechaF);
      if (qT.exec()) {
        QMap<QString, QJsonArray> tiendasMap;
        while (qT.next()) {
          QString nTienda = qT.value("nombre_tienda").toString();
          QJsonObject tItem;
          tItem["dia_semana"] = qT.value("dia_semana").toString();
          tItem["total_facturado"] =
              QString::number(qT.value("total_facturado").toDouble(), 'f', 2) +
              " €";
          tItem["total_tickets"] = qT.value("total_tickets").toInt();
          tiendasMap[nTienda].append(tItem);
        }
        QJsonObject desTiendas;
        for (auto it = tiendasMap.begin(); it != tiendasMap.end(); ++it) {
          desTiendas[it.key()] = it.value();
        }
        res["desglose_por_tienda"] = desTiendas;
      }
    }

    res["tipo_resultado"] = "ranking_dias_semana_facturacion";
    res["tienda_consultada"] = tiendaFiltro;
    res["periodo"] = QString("Del %1 al %2")
                         .arg(!fechaI.isEmpty() ? fechaI : "inicio",
                              !fechaF.isEmpty() ? fechaF : "fin");
    res["total_dias_devueltos"] = diasArray.size();
    if (!diasArray.isEmpty()) {
      res["mejor_dia_semana"] =
          diasArray.first().toObject().value("dia_semana").toString();
    }
    res["dias_semana"] = diasArray;
    return res;
  }

  if ((!horaI.isEmpty() || !horaF.isEmpty()) && args.value("limite").toInt() <= 0 &&
      args.value("limit").toInt() <= 0) {
    limite = 12;
  }

  QJsonArray horasArray;
  QSqlQuery q(db);
  QString sql;
  if (esNube) {
    sql = "SELECT HOUR(hora) AS franja_horaria, "
          "CONCAT(LPAD(HOUR(hora), 2, '0'), ':00 - ', LPAD(HOUR(hora)+1, 2, "
          "'0'), ':00') AS intervalo, "
          "COUNT(DISTINCT CONCAT(id_tienda, '_', ticket)) AS total_tickets, "
          "ROUND(SUM(total), 2) AS total_facturado, "
          "ROUND(AVG(total), 2) AS ticket_medio "
          "FROM tickets_nube "
          "WHERE hora IS NOT NULL AND hora != '00:00:00' ";
    if (idTiendaFiltro > 0)
      sql += QString("AND id_tienda = %1 ").arg(idTiendaFiltro);
    if (!fechaI.isEmpty())
      sql += "AND fecha >= :f1 ";
    if (!fechaF.isEmpty())
      sql += "AND fecha <= :f2 ";
    if (!horaI.isEmpty())
      sql += "AND hora >= :h1 ";
    if (!horaF.isEmpty())
      sql += "AND hora <= :h2 ";
    sql += "GROUP BY HOUR(hora) ORDER BY total_facturado DESC LIMIT :limite";
  } else {
    sql = "SELECT HOUR(hora) AS franja_horaria, "
          "CONCAT(LPAD(HOUR(hora), 2, '0'), ':00 - ', LPAD(HOUR(hora)+1, 2, "
          "'0'), ':00') AS intervalo, "
          "COUNT(DISTINCT ticket) AS total_tickets, "
          "ROUND(SUM(total), 2) AS total_facturado, "
          "ROUND(AVG(total), 2) AS ticket_medio "
          "FROM tickets "
          "WHERE hora IS NOT NULL AND hora != '00:00:00' ";
    if (!fechaI.isEmpty())
      sql += "AND fecha >= :f1 ";
    if (!fechaF.isEmpty())
      sql += "AND fecha <= :f2 ";
    if (!horaI.isEmpty())
      sql += "AND hora >= :h1 ";
    if (!horaF.isEmpty())
      sql += "AND hora <= :h2 ";
    sql += "GROUP BY HOUR(hora) ORDER BY total_facturado DESC LIMIT :limite";
  }

  q.prepare(sql);
  if (!fechaI.isEmpty())
    q.bindValue(":f1", fechaI);
  if (!fechaF.isEmpty())
    q.bindValue(":f2", fechaF);
  if (!horaI.isEmpty())
    q.bindValue(":h1", horaI);
  if (!horaF.isEmpty())
    q.bindValue(":h2", horaF);
  q.bindValue(":limite", limite);

  if (q.exec()) {
    int pos = 1;
    while (q.next()) {
      QJsonObject hObj;
      hObj["posicion"] = pos++;
      hObj["hora"] = q.value("franja_horaria").toInt();
      hObj["intervalo_horario"] = q.value("intervalo").toString();
      hObj["total_facturado"] =
          QString::number(q.value("total_facturado").toDouble(), 'f', 2) + " €";
      hObj["total_tickets"] = q.value("total_tickets").toInt();
      hObj["ticket_medio"] =
          QString::number(q.value("ticket_medio").toDouble(), 'f', 2) + " €";
      horasArray.append(hObj);
    }
  }

  if (esNube && idTiendaFiltro == 0) {
    QSqlQuery qT(db);
    QString sqlT = "SELECT t.id_tienda, COALESCE(ti.nombre, CONCAT('Tienda ', "
                   "t.id_tienda)) AS nombre_tienda, "
                   "HOUR(t.hora) AS franja_horaria, "
                   "CONCAT(LPAD(HOUR(t.hora), 2, '0'), ':00 - ', "
                   "LPAD(HOUR(t.hora)+1, 2, '0'), ':00') AS intervalo, "
                   "COUNT(DISTINCT t.ticket) AS total_tickets, "
                   "ROUND(SUM(t.total), 2) AS total_facturado "
                   "FROM tickets_nube t "
                   "LEFT JOIN tiendas ti ON t.id_tienda = ti.id "
                   "WHERE t.hora IS NOT NULL AND t.hora != '00:00:00' ";
    if (!fechaI.isEmpty())
      sqlT += "AND t.fecha >= :f1 ";
    if (!fechaF.isEmpty())
      sqlT += "AND t.fecha <= :f2 ";
    sqlT += "GROUP BY t.id_tienda, HOUR(t.hora) "
            "ORDER BY t.id_tienda ASC, total_facturado DESC";
    qT.prepare(sqlT);
    if (!fechaI.isEmpty())
      qT.bindValue(":f1", fechaI);
    if (!fechaF.isEmpty())
      qT.bindValue(":f2", fechaF);
    if (qT.exec()) {
      QMap<QString, QJsonArray> tiendasMap;
      QMap<QString, int> conteoTienda;
      while (qT.next()) {
        QString nTienda = qT.value("nombre_tienda").toString();
        int cnt = conteoTienda.value(nTienda, 0);
        if (cnt < limite) {
          conteoTienda[nTienda] = cnt + 1;
          QJsonObject tItem;
          tItem["posicion"] = cnt + 1;
          tItem["intervalo_horario"] = qT.value("intervalo").toString();
          tItem["total_facturado"] =
              QString::number(qT.value("total_facturado").toDouble(), 'f', 2) +
              " €";
          tItem["total_tickets"] = qT.value("total_tickets").toInt();
          tiendasMap[nTienda].append(tItem);
        }
      }
      QJsonObject desTiendas;
      for (auto it = tiendasMap.begin(); it != tiendasMap.end(); ++it) {
        desTiendas[it.key()] = it.value();
      }
      res["desglose_por_tienda"] = desTiendas;
    }
  }

  res["tipo_resultado"] = "ranking_horas_facturacion";
  res["tienda_consultada"] = tiendaFiltro;
  res["total_franjas_devueltas"] = horasArray.size();
  res["horas_mas_facturacion"] = horasArray;
  return res;
}

/**
 * @brief Consulta la mercancía y género que las tiendas tienen en salidas /
 * traspasos para otras tiendas. Permite filtrar por tienda de origen, tienda de
 * destino, producto, estado (pendientes/preparación o enviadas) y fechas.
 */
QJsonObject AsistenteIA::toolConsultarSalidasTiendas(const QJsonObject &args) {
  // Validación defensiva de permisos para salidas o movimientos de almacén
  if (conf && conf->permisos() && !conf->permisos()->tiene("salidas") &&
      !conf->permisos()->tiene("movimientos")) {
    QJsonObject res;
    res["error"] = "Permiso denegado: El usuario activo no tiene autorización "
                   "para consultar salidas de género o traspasos.";
    return res;
  }

  QString origenFiltro = args.value("tienda_origen").toString().trimmed();
  if (origenFiltro.isEmpty())
    origenFiltro = args.value("origen").toString().trimmed();
  if (origenFiltro.isEmpty())
    origenFiltro = args.value("tienda").toString().trimmed();

  QString destinoFiltro = args.value("tienda_destino").toString().trimmed();
  if (destinoFiltro.isEmpty())
    destinoFiltro = args.value("destino").toString().trimmed();
  if (destinoFiltro.isEmpty())
    destinoFiltro = args.value("hacia").toString().trimmed();

  QString userText;
  for (int idx = m_historial.size() - 1; idx >= 0; --idx) {
    QJsonObject msgObj = m_historial[idx].toObject();
    if (msgObj.value("role").toString() == "user") {
      userText = msgObj.value("content").toString().toLower();
      break;
    }
  }

  if (origenFiltro.isEmpty() || origenFiltro == "todas") {
    const QString tiendaDetectada = detectarNombreTiendaEnTexto(userText);
    if (!tiendaDetectada.isEmpty())
      origenFiltro = tiendaDetectada;
    else if (userText.contains("local"))
      origenFiltro = "local";
  }
  if (origenFiltro.isEmpty())
    origenFiltro = "todas";

  QString producto = args.value("producto").toString().trimmed();
  if (producto.isEmpty())
    producto = args.value("articulo").toString().trimmed();
  if (producto.isEmpty())
    producto = args.value("termino").toString().trimmed();
  if (producto.isEmpty())
    producto = args.value("cod").toString().trimmed();
  if (producto.isEmpty())
    producto = args.value("codigo").toString().trimmed();

  QString estado = args.value("estado").toString().trimmed().toLower();
  if (estado.isEmpty())
    estado = args.value("tipo").toString().trimmed().toLower();
  if (userText.contains("salidagenero_tmp") ||
      userText.contains("saligagenero_tmp") ||
      userText.contains("salidas_tmp") || userText.contains("pendiente") ||
      userText.contains("preparaci") || userText.contains("en salidas") ||
      userText.contains("hay salidas") || userText.contains("sin aceptar")) {
    estado = "pendientes";
  }

  QString fechaI = args.value("fecha_inicio").toString().trimmed();
  if (fechaI.isEmpty())
    fechaI = args.value("fecha").toString().trimmed();
  QString fechaF = args.value("fecha_fin").toString().trimmed();

  // Normalizar formato "yyyy-MM" si el modelo solo pasa año y mes
  static const QRegularExpression regMes("^(\\d{4})-(\\d{2})$");
  if (regMes.match(fechaI).hasMatch()) {
    QDate dMes = QDate::fromString(fechaI + "-01", "yyyy-MM-dd");
    if (dMes.isValid()) {
      fechaI = dMes.toString("yyyy-MM-dd");
      if (fechaF.isEmpty()) {
        fechaF = QDate(dMes.year(), dMes.month(), dMes.daysInMonth())
                     .toString("yyyy-MM-dd");
      }
    }
  }
  if (regMes.match(fechaF).hasMatch()) {
    QDate dMes = QDate::fromString(fechaF + "-01", "yyyy-MM-dd");
    if (dMes.isValid()) {
      fechaF = QDate(dMes.year(), dMes.month(), dMes.daysInMonth())
                   .toString("yyyy-MM-dd");
    }
  }

  int limite = args.value("limite").toInt();
  if (limite <= 0)
    limite = args.value("limit").toInt();
  if (esPeticionDeUnSoloRegistro(userText, args)) {
    limite = 1;
  } else if (limite <= 0 || limite > 50) {
    limite = 30;
  }

  // Regla de negocio: si el usuario pregunta en presente ("hay productos en
  // salidas", "¿qué salidas hay?", "salidas a Casablanca") y no aporta fechas
  // ni pide explícitamente "enviadas"/"histórico", se consultan las salidas
  // pendientes sin aceptar / en preparación (salidaGenero_tmp) en vez de
  // retornar cientos de líneas históricas antiguas.
  bool soloPendientesArg = args.value("solo_pendientes").toBool();
  bool pideEnviadasExplicitamente =
      (estado.contains("envi") || estado.contains("proc") ||
       estado.contains("hist") || userText.contains("enviad") ||
       userText.contains("procesad") || userText.contains("histór") ||
       userText.contains("histor") || userText.contains("recibid") ||
       !fechaI.isEmpty() || !fechaF.isEmpty());

  if (soloPendientesArg) {
    estado = "pendientes";
  } else if (estado.isEmpty()) {
    if (pideEnviadasExplicitamente) {
      estado = "enviadas";
    } else {
      // Por defecto en tienda, consultar salidas sin aceptar / borradores para
      // resolver qué género está pendiente
      estado = "pendientes";
    }
  } else if (estado.contains("toda") && !pideEnviadasExplicitamente) {
    estado = "todas";
  }

  bool consultarPendientes =
      (estado.contains("pend") || estado.contains("prep") ||
       estado.contains("borr") || estado.contains("sin_aceptar") ||
       estado.contains("toda"));
  bool consultarEnviadas =
      (estado.contains("envi") || estado.contains("proc") ||
       estado.contains("hist") || estado.contains("toda"));

  QJsonObject res;
  QJsonArray arrayPendientes;
  QJsonArray arrayEnviadas;
  QMap<QString, double> unidadesPorDestino;
  QMap<QString, int> lineasPorDestino;
  QMap<QString, double> unidadesPorOrigen;
  QMap<QString, int> lineasPorOrigen;
  double totalUnidadesGlobal = 0.0;

  // 1. Consultar salidas en preparación / pendientes (salidaGenero_tmp) en las
  // tiendas activas
  if (consultarPendientes) {
    QStringList conexionesOrigen = resolverConexiones(origenFiltro);
    for (const QString &connName : conexionesOrigen) {
      if (!QSqlDatabase::contains(connName) ||
          !QSqlDatabase::database(connName).isOpen()) {
        continue;
      }

      QSqlDatabase db = QSqlDatabase::database(connName);
      QString nombreOrigen =
          (connName == "DB" || (conf && connName == conf->getConexionLocal()))
              ? "Tienda Local"
              : connName;

      QString sql = "SELECT s.id, s.cod, DATE_FORMAT(s.fechaEntrada, "
                    "'%Y-%m-%d') AS fecha_ent, "
                    "s.descripcion, s.cantidad, DATE_FORMAT(s.fechaCaducidad, "
                    "'%Y-%m-%d') AS fecha_cad, "
                    "s.pvp, s.idTienda, COALESCE(t.nombre, CONCAT('Tienda ', "
                    "s.idTienda)) AS nombre_destino "
                    "FROM salidaGenero_tmp s "
                    "LEFT JOIN tiendas t ON s.idTienda = t.id "
                    "WHERE 1=1 ";

      if (!destinoFiltro.isEmpty() &&
          !destinoFiltro.contains("toda", Qt::CaseInsensitive)) {
        sql += "AND (LOWER(t.nombre) LIKE :dest OR s.idTienda = :idDest) ";
      }
      if (!producto.isEmpty()) {
        sql += "AND (s.descripcion LIKE :prod OR s.cod LIKE :prod2) ";
      }
      if (!fechaI.isEmpty()) {
        sql += "AND s.fechaEntrada >= :f1 ";
      }
      if (!fechaF.isEmpty()) {
        sql += "AND s.fechaEntrada <= :f2 ";
      }
      sql += QString("ORDER BY s.id DESC LIMIT %1").arg(limite);

      QSqlQuery q(db);
      q.prepare(sql);
      if (!destinoFiltro.isEmpty() &&
          !destinoFiltro.contains("toda", Qt::CaseInsensitive)) {
        q.bindValue(":dest", "%" + destinoFiltro.toLower() + "%");
        q.bindValue(":idDest", destinoFiltro.toInt());
      }
      if (!producto.isEmpty()) {
        q.bindValue(":prod", "%" + producto + "%");
        q.bindValue(":prod2", "%" + producto + "%");
      }
      if (!fechaI.isEmpty())
        q.bindValue(":f1", fechaI);
      if (!fechaF.isEmpty())
        q.bindValue(":f2", fechaF);

      if (q.exec()) {
        while (q.next()) {
          QJsonObject item;
          QString dest = q.value("nombre_destino").toString();
          double cant = q.value("cantidad").toDouble();

          item["id"] = q.value("id").toInt();
          item["tienda_origen"] = nombreOrigen;
          item["tienda_destino"] = dest;
          item["codigo"] = q.value("cod").toString();
          item["producto"] = q.value("descripcion").toString();
          item["cantidad"] = cant;
          item["fecha_caducidad"] = q.value("fecha_cad").toString();
          item["fecha_preparacion"] = q.value("fecha_ent").toString();
          item["pvp"] =
              QString::number(q.value("pvp").toDouble(), 'f', 2) + " €";
          item["estado"] = "En preparación (Borrador)";

          arrayPendientes.append(item);
          unidadesPorDestino[dest] += cant;
          lineasPorDestino[dest]++;
          unidadesPorOrigen[nombreOrigen] += cant;
          lineasPorOrigen[nombreOrigen]++;
          totalUnidadesGlobal += cant;
        }
      }
    }
  }

  // 2. Consultar salidas enviadas / procesadas (salidas_nube o salidaGenero)
  if (consultarEnviadas) {
    bool consultadoNube = false;

    // Opción A: Consultar en la base de datos de la Nube si está activa
    QSqlDatabase dbNube = obtenerBaseDatosNube();
    if (dbNube.isOpen()) {
      QString sql =
          "SELECT s.id_local, s.id_tienda_origen, COALESCE(t_orig.nombre, "
          "CONCAT('Tienda ', s.id_tienda_origen)) AS nombre_origen, "
          "s.idTienda_destino, COALESCE(t_dest.nombre, CONCAT('Tienda ', "
          "s.idTienda_destino)) AS nombre_destino, "
          "s.cod, DATE_FORMAT(s.fechaEntrada, '%Y-%m-%d') AS fecha_ent, "
          "s.descripcion, s.cantidad, "
          "DATE_FORMAT(s.fechaCaducidad, '%Y-%m-%d') AS fecha_cad, s.pvp "
          "FROM salidas_nube s "
          "LEFT JOIN tiendas t_orig ON s.id_tienda_origen = t_orig.id "
          "LEFT JOIN tiendas t_dest ON s.idTienda_destino = t_dest.id "
          "WHERE 1=1 ";

      if (!origenFiltro.isEmpty() &&
          !origenFiltro.contains("toda", Qt::CaseInsensitive) &&
          origenFiltro != "local") {
        sql += "AND (LOWER(t_orig.nombre) LIKE :orig OR s.id_tienda_origen = "
               ":idOrig) ";
      }
      if (!destinoFiltro.isEmpty() &&
          !destinoFiltro.contains("toda", Qt::CaseInsensitive)) {
        sql += "AND (LOWER(t_dest.nombre) LIKE :dest OR s.idTienda_destino = "
               ":idDest) ";
      }
      if (!producto.isEmpty()) {
        sql += "AND (s.descripcion LIKE :prod OR s.cod LIKE :prod2) ";
      }
      if (!fechaI.isEmpty()) {
        sql += "AND s.fechaEntrada >= :f1 ";
      }
      if (!fechaF.isEmpty()) {
        sql += "AND s.fechaEntrada <= :f2 ";
      }
      sql += QString("ORDER BY s.fechaEntrada DESC, s.id_local DESC LIMIT %1")
                 .arg(limite);

      QSqlQuery q(dbNube);
      q.prepare(sql);
      if (!origenFiltro.isEmpty() &&
          !origenFiltro.contains("toda", Qt::CaseInsensitive) &&
          origenFiltro != "local") {
        q.bindValue(":orig", "%" + origenFiltro.toLower() + "%");
        q.bindValue(":idOrig", origenFiltro.toInt());
      }
      if (!destinoFiltro.isEmpty() &&
          !destinoFiltro.contains("toda", Qt::CaseInsensitive)) {
        q.bindValue(":dest", "%" + destinoFiltro.toLower() + "%");
        q.bindValue(":idDest", destinoFiltro.toInt());
      }
      if (!producto.isEmpty()) {
        q.bindValue(":prod", "%" + producto + "%");
        q.bindValue(":prod2", "%" + producto + "%");
      }
      if (!fechaI.isEmpty())
        q.bindValue(":f1", fechaI);
      if (!fechaF.isEmpty())
        q.bindValue(":f2", fechaF);

      if (q.exec()) {
        consultadoNube = true;
        while (q.next()) {
          QJsonObject item;
          QString orig = q.value("nombre_origen").toString();
          QString dest = q.value("nombre_destino").toString();
          double cant = q.value("cantidad").toDouble();

          item["id"] = q.value("id_local").toInt();
          item["tienda_origen"] = orig;
          item["tienda_destino"] = dest;
          item["codigo"] = q.value("cod").toString();
          item["producto"] = q.value("descripcion").toString();
          item["cantidad"] = cant;
          item["fecha_caducidad"] = q.value("fecha_cad").toString();
          item["fecha_envio"] = q.value("fecha_ent").toString();
          item["pvp"] =
              QString::number(q.value("pvp").toDouble(), 'f', 2) + " €";
          item["estado"] = "Enviado (Procesado)";

          arrayEnviadas.append(item);
          unidadesPorDestino[dest] += cant;
          lineasPorDestino[dest]++;
          unidadesPorOrigen[orig] += cant;
          lineasPorOrigen[orig]++;
          totalUnidadesGlobal += cant;
        }
      }
    }

    // Opción B: Consultar tabla local/remota salidaGenero si no se consultó en
    // nube
    if (!consultadoNube) {
      QStringList conexionesOrigen = resolverConexiones(origenFiltro);
      for (const QString &connName : conexionesOrigen) {
        if (!QSqlDatabase::contains(connName) ||
            !QSqlDatabase::database(connName).isOpen()) {
          continue;
        }

        QSqlDatabase db = QSqlDatabase::database(connName);
        QString nombreOrigen =
            (connName == "DB" || (conf && connName == conf->getConexionLocal()))
                ? "Tienda Local"
                : connName;

        QString sql = "SELECT s.id, s.cod, DATE_FORMAT(s.fechaEntrada, "
                      "'%Y-%m-%d') AS fecha_ent, "
                      "s.descripcion, s.cantidad, "
                      "DATE_FORMAT(s.fechaCaducidad, '%Y-%m-%d') AS fecha_cad, "
                      "s.pvp, s.idTienda, COALESCE(t.nombre, CONCAT('Tienda ', "
                      "s.idTienda)) AS nombre_destino "
                      "FROM salidaGenero s "
                      "LEFT JOIN tiendas t ON s.idTienda = t.id "
                      "WHERE 1=1 ";

        if (!destinoFiltro.isEmpty() &&
            !destinoFiltro.contains("toda", Qt::CaseInsensitive)) {
          sql += "AND (LOWER(t.nombre) LIKE :dest OR s.idTienda = :idDest) ";
        }
        if (!producto.isEmpty()) {
          sql += "AND (s.descripcion LIKE :prod OR s.cod LIKE :prod2) ";
        }
        if (!fechaI.isEmpty()) {
          sql += "AND s.fechaEntrada >= :f1 ";
        }
        if (!fechaF.isEmpty()) {
          sql += "AND s.fechaEntrada <= :f2 ";
        }
        sql += "ORDER BY s.fechaEntrada DESC, s.id DESC LIMIT :limite";

        QSqlQuery q(db);
        q.prepare(sql);
        if (!destinoFiltro.isEmpty() &&
            !destinoFiltro.contains("toda", Qt::CaseInsensitive)) {
          q.bindValue(":dest", "%" + destinoFiltro.toLower() + "%");
          q.bindValue(":idDest", destinoFiltro.toInt());
        }
        if (!producto.isEmpty()) {
          q.bindValue(":prod", "%" + producto + "%");
          q.bindValue(":prod2", "%" + producto + "%");
        }
        if (!fechaI.isEmpty())
          q.bindValue(":f1", fechaI);
        if (!fechaF.isEmpty())
          q.bindValue(":f2", fechaF);
        q.bindValue(":limite", limite);

        if (q.exec()) {
          while (q.next()) {
            QJsonObject item;
            QString dest = q.value("nombre_destino").toString();
            double cant = q.value("cantidad").toDouble();

            item["id"] = q.value("id").toInt();
            item["tienda_origen"] = nombreOrigen;
            item["tienda_destino"] = dest;
            item["codigo"] = q.value("cod").toString();
            item["producto"] = q.value("descripcion").toString();
            item["cantidad"] = cant;
            item["fecha_caducidad"] = q.value("fecha_cad").toString();
            item["fecha_envio"] = q.value("fecha_ent").toString();
            item["pvp"] =
                QString::number(q.value("pvp").toDouble(), 'f', 2) + " €";
            item["estado"] = "Enviado (Procesado)";

            arrayEnviadas.append(item);
            unidadesPorDestino[dest] += cant;
            lineasPorDestino[dest]++;
            unidadesPorOrigen[nombreOrigen] += cant;
            lineasPorOrigen[nombreOrigen]++;
            totalUnidadesGlobal += cant;
          }
        }
      }
    }
  }

  // Construir resumen por tiendas de destino
  QJsonObject resumenDestinoObj;
  for (auto it = unidadesPorDestino.begin(); it != unidadesPorDestino.end();
       ++it) {
    QJsonObject info;
    info["unidades_totales"] = it.value();
    info["total_lineas"] = lineasPorDestino.value(it.key());
    resumenDestinoObj[it.key()] = info;
  }

  // Construir resumen por tiendas de origen
  QJsonObject resumenOrigenObj;
  for (auto it = unidadesPorOrigen.begin(); it != unidadesPorOrigen.end();
       ++it) {
    QJsonObject info;
    info["unidades_totales"] = it.value();
    info["total_lineas"] = lineasPorOrigen.value(it.key());
    resumenOrigenObj[it.key()] = info;
  }

  res["tipo_resultado"] = "salidas_traspasos_tiendas";
  res["filtro_tienda_origen"] = origenFiltro;
  res["filtro_tienda_destino"] =
      destinoFiltro.isEmpty() ? "todas" : destinoFiltro;
  if (!producto.isEmpty())
    res["filtro_producto"] = producto;
  res["total_unidades"] = totalUnidadesGlobal;
  res["total_lineas_encontradas"] =
      arrayPendientes.size() + arrayEnviadas.size();
  res["salidas_en_preparacion_pendientes"] = arrayPendientes;
  res["salidas_enviadas_procesadas"] = arrayEnviadas;
  res["resumen_por_destino"] = resumenDestinoObj;
  res["resumen_por_origen"] = resumenOrigenObj;

  if (consultarPendientes && !consultarEnviadas && arrayPendientes.isEmpty()) {
    res["mensaje"] = "No hay salidas ni traspasos pendientes sin aceptar o en "
                     "preparación en estos momentos.";
    res["aviso"] =
        "Para consultar el histórico de traspasos ya enviados y recibidos "
        "anteriormente, indique estado: 'enviadas' o un rango de fechas.";
  }

  return res;
}

/**
 * @brief Consulta pedidos a proveedores, tanto aceptados (históricos) como sin
 * aceptar/pendientes (en preparación). Permite filtrar por fechas, proveedor,
 * producto, estado, ID de pedido y tienda, incluyendo desglose de líneas.
 */
QJsonObject AsistenteIA::toolConsultarPedidos(const QJsonObject &args) {
  // Validación defensiva de permisos para gestión de pedidos de compra
  if (conf && conf->permisos() &&
      !conf->permisos()->tiene("gestionar_pedidos")) {
    QJsonObject res;
    res["error"] = "Permiso denegado: El usuario activo no tiene autorización "
                   "para consultar pedidos de compra.";
    return res;
  }

  QString userText = obtenerUltimoTextoUsuario();
  QString estado = args.value("estado").toString().trimmed().toLower();
  if (estado.isEmpty())
    estado = args.value("tipo").toString().trimmed().toLower();

  // Detección estricta: los pedidos sin aceptar son borradores temporales de lo
  // que se va a pedir. Solo se consultan si el usuario lo pide explícitamente.
  bool pidePendientesExplicitamente =
      (userText.contains("pendiente") || userText.contains("sin aceptar") ||
       userText.contains("por aceptar") ||
       userText.contains("en preparación") ||
       userText.contains("en preparacion") || userText.contains("borrador") ||
       userText.contains("voy a pedir") || userText.contains("albaranes_tmp") ||
       userText.contains("lineaspedido_tmp") || estado.contains("pend") ||
       estado.contains("sin_ac") || estado.contains("borr") ||
       estado.contains("prep"));

  bool consultarPendientes = false;
  bool consultarAceptados = true;

  if (pidePendientesExplicitamente) {
    consultarPendientes = true;
    consultarAceptados =
        (estado == "todos" || userText.contains("todos los pedidos"));
    estado = "sin_aceptar";
  } else {
    consultarPendientes = false;
    consultarAceptados = true;
    estado = "aceptados";
  }

  QString proveedor = args.value("proveedor").toString().trimmed();
  if (proveedor.isEmpty())
    proveedor = args.value("prov").toString().trimmed();

  QString producto = args.value("producto").toString().trimmed();
  if (producto.isEmpty())
    producto = args.value("articulo").toString().trimmed();
  if (producto.isEmpty())
    producto = args.value("item").toString().trimmed();

  QString idPedidoFiltro = args.value("id_pedido").toString().trimmed();
  if (idPedidoFiltro.isEmpty())
    idPedidoFiltro = args.value("npedido").toString().trimmed();
  if (idPedidoFiltro.isEmpty())
    idPedidoFiltro = args.value("pedido").toString().trimmed();

  QString fechaI = args.value("fecha_inicio").toString().trimmed();
  if (fechaI.isEmpty())
    fechaI = args.value("fecha").toString().trimmed();
  QString fechaF = args.value("fecha_fin").toString().trimmed();

  // Normalizar formato "yyyy-MM" si el modelo solo pasa año y mes
  static const QRegularExpression regMes("^(\\d{4})-(\\d{2})$");
  if (regMes.match(fechaI).hasMatch()) {
    QDate dMes = QDate::fromString(fechaI + "-01", "yyyy-MM-dd");
    if (dMes.isValid()) {
      fechaI = dMes.toString("yyyy-MM-dd");
      if (fechaF.isEmpty()) {
        fechaF = QDate(dMes.year(), dMes.month(), dMes.daysInMonth())
                     .toString("yyyy-MM-dd");
      }
    }
  }
  if (regMes.match(fechaF).hasMatch()) {
    QDate dMes = QDate::fromString(fechaF + "-01", "yyyy-MM-dd");
    if (dMes.isValid()) {
      fechaF = QDate(dMes.year(), dMes.month(), dMes.daysInMonth())
                   .toString("yyyy-MM-dd");
    }
  }

  QString tiendaFiltro = args.value("tienda").toString().trimmed();
  if (tiendaFiltro.isEmpty())
    tiendaFiltro = args.value("tienda_origen").toString().trimmed();
  if (tiendaFiltro.isEmpty())
    tiendaFiltro = args.value("sucursal").toString().trimmed();
  if (tiendaFiltro.isEmpty())
    tiendaFiltro = args.value("store").toString().trimmed();

  // Corrección defensiva: si la IA confundió el nombre de una tienda con el proveedor
  if (!proveedor.isEmpty()) {
    if (!detectarNombreTiendaEnTexto(proveedor).isEmpty()) {
      if (tiendaFiltro.isEmpty() || tiendaFiltro == "todas") {
        tiendaFiltro = proveedor;
      }
      proveedor.clear();
    }
  }

  // Si la IA no pasó el argumento pero el usuario mencionó una tienda física en
  // el mensaje
  if (tiendaFiltro.isEmpty()) {
    const QString tiendaDetectada = detectarNombreTiendaEnTexto(userText);
    if (!tiendaDetectada.isEmpty())
      tiendaFiltro = tiendaDetectada;
    else if (userText.contains("local"))
      tiendaFiltro = "local";
  }
  if (tiendaFiltro.isEmpty())
    tiendaFiltro = "todas";

  bool pideSoloListado =
      producto.isEmpty() && idPedidoFiltro.isEmpty() &&
      !userText.contains("articul") && !userText.contains("product") &&
      !userText.contains("detall") && !userText.contains("que ha comprado") &&
      (userText.contains("listad") || userText.contains("lista") ||
       userText.contains("factur") || userText.contains("albaran"));

  bool incluirLineas = args.contains("incluir_lineas")
                           ? args.value("incluir_lineas").toBool(true)
                           : !pideSoloListado;

  int limite = args.value("limite").toInt();
  if (limite <= 0)
    limite = args.value("limit").toInt();
  if (esPeticionDeUnSoloRegistro(userText, args)) {
    limite = 1;
  } else if (limite <= 0 || limite > 50) {
    limite = pideSoloListado ? 50 : 20;
  }

  QJsonObject res;
  QJsonArray arrayPendientes;
  QJsonArray arrayAceptados;
  double importeTotalGlobal = 0.0;

  QStringList conexiones = resolverConexiones(tiendaFiltro);

  // Pre-resolución: Si se pasa un proveedor que en realidad es una
  // marca/fabricante (ej. Bizilur, Natulim), detectarlo y convertirlo en
  // búsqueda por producto/marca para no bloquear la consulta.
  QSqlDatabase dbLocal =
      QSqlDatabase::database(conf ? conf->getConexionLocal() : "DB");
  if (!proveedor.isEmpty() && producto.isEmpty() && dbLocal.isOpen()) {
    QSqlQuery qProv(dbLocal);
    qProv.prepare(
        "SELECT COUNT(*) FROM proveedores WHERE LOWER(nombre) LIKE :p");
    qProv.bindValue(":p", "%" + proveedor.toLower() + "%");
    if (qProv.exec() && qProv.next() && qProv.value(0).toInt() == 0) {
      // No existe como proveedor directo, comprobar si es fabricante/marca
      QSqlQuery qFab(dbLocal);
      qFab.prepare("SELECT id, nombre FROM fabricantes WHERE LOWER(nombre) "
                   "LIKE :f LIMIT 1");
      qFab.bindValue(":f", "%" + proveedor.toLower() + "%");
      if (qFab.exec() && qFab.next()) {
        producto = proveedor;
        proveedor.clear();
      }
    }
  }

  // Pre-resolución: Obtener códigos exactos del producto/marca desde el maestro
  // de artículos (indexados en lineaspedido)
  QStringList codigosArticulo;
  if (!producto.isEmpty()) {
    codigosArticulo.append(producto.trimmed());
    if (dbLocal.isOpen()) {
      QSqlQuery qArt(dbLocal);
      qArt.prepare("SELECT cod FROM articulos WHERE LOWER(descripcion) LIKE :d "
                   "OR cod = :c "
                   "OR fabricante IN (SELECT id FROM fabricantes WHERE "
                   "LOWER(nombre) LIKE :d) LIMIT 50");
      qArt.bindValue(":d", "%" + producto.toLower() + "%");
      qArt.bindValue(":c", producto.trimmed());
      if (qArt.exec()) {
        while (qArt.next()) {
          QString c = qArt.value(0).toString().trimmed();
          if (!c.isEmpty() && !codigosArticulo.contains(c)) {
            codigosArticulo.append(c);
          }
        }
      }
    }
  }

  // ─────────────────────────────────────────────────────────────────────────
  // 1. Consultar Pedidos Sin Aceptar / Pendientes (albaranes_tmp +
  // lineaspedido_tmp)
  // ─────────────────────────────────────────────────────────────────────────
  if (consultarPendientes) {
    for (const QString &connName : conexiones) {
      if (!QSqlDatabase::contains(connName) ||
          !QSqlDatabase::database(connName).isOpen()) {
        continue;
      }

      QSqlDatabase db = QSqlDatabase::database(connName);
      QString nombreTienda =
          (connName == "DB" || (conf && connName == conf->getConexionLocal()))
              ? "Tienda Local"
              : connName;

      // Optimización: si se busca por producto, buscar directamente por código
      // indexado en lineaspedido_tmp
      QStringList idsTmpMatching;
      if (!producto.isEmpty()) {
        QStringList escapedCodigos;
        for (const QString &c : codigosArticulo)
          escapedCodigos.append("'" + c + "'");

        QSqlQuery qFiltroTmp(db);
        QString sqlFiltroTmp =
            QString(
                "SELECT DISTINCT idPedido FROM lineaspedido_tmp WHERE cod IN "
                "(%1) "
                "OR LOWER(descripcion) LIKE :desc ORDER BY id DESC LIMIT 50")
                .arg(escapedCodigos.join(","));
        qFiltroTmp.prepare(sqlFiltroTmp);
        qFiltroTmp.bindValue(":desc", "%" + producto.toLower() + "%");
        if (qFiltroTmp.exec()) {
          while (qFiltroTmp.next()) {
            QString d = qFiltroTmp.value(0).toString().trimmed();
            if (!d.isEmpty())
              idsTmpMatching.append("'" + d + "'");
          }
        }
        if (idsTmpMatching.isEmpty()) {
          // No hay pedidos pendientes con este producto en esta tienda
          continue;
        }
      }

      QString sql = "SELECT a.id, a.idProveedor, COALESCE(p.nombre, 'Sin "
                    "Proveedor') AS nombre_proveedor, "
                    "a.npedido, "
                    "COALESCE(DATE_FORMAT(a.fechaPedido, '%Y-%m-%d'), "
                    "a.fechaPedido, '') AS fecha_ped, "
                    "COALESCE(a.notas, '') AS notas "
                    "FROM albaranes_tmp a "
                    "LEFT JOIN proveedores p ON a.idProveedor = p.idProveedor "
                    "WHERE 1=1 ";

      if (!proveedor.isEmpty()) {
        sql += "AND (LOWER(p.nombre) LIKE :prov OR a.idProveedor = :idProv) ";
      }
      if (!idPedidoFiltro.isEmpty()) {
        sql += "AND (a.id = :idPed OR a.npedido LIKE :nPed) ";
      }
      if (!fechaI.isEmpty()) {
        sql += "AND a.fechaPedido >= :f1 ";
      }
      if (!fechaF.isEmpty()) {
        sql += "AND a.fechaPedido <= :f2 ";
      }
      if (!idsTmpMatching.isEmpty()) {
        sql += QString("AND (a.id IN (%1) OR a.npedido IN (%1)) ")
                   .arg(idsTmpMatching.join(","));
      }
      sql += QString(" ORDER BY a.id DESC LIMIT %1").arg(limite);

      QSqlQuery q(db);
      q.prepare(sql);
      if (!proveedor.isEmpty()) {
        q.bindValue(":prov", "%" + proveedor.toLower() + "%");
        q.bindValue(":idProv", proveedor.toInt());
      }
      if (!idPedidoFiltro.isEmpty()) {
        q.bindValue(":idPed", idPedidoFiltro.toInt());
        q.bindValue(":nPed", "%" + idPedidoFiltro + "%");
      }
      if (!fechaI.isEmpty())
        q.bindValue(":f1", fechaI);
      if (!fechaF.isEmpty())
        q.bindValue(":f2", fechaF);

      if (q.exec()) {
        while (q.next()) {
          int idPed = q.value("id").toInt();
          QString provNom = q.value("nombre_proveedor").toString();
          QString numPed = q.value("npedido").toString();
          QString fPed = q.value("fecha_ped").toString();
          QString notas = q.value("notas").toString();

          // Consultar líneas del pedido temporal
          QSqlQuery qLineas(db);
          qLineas.prepare(
              "SELECT id, cod, descripcion, cantidad, bonificacion, lote, "
              "COALESCE(DATE_FORMAT(fc, '%Y-%m-%d'), fc, '') AS fecha_cad, "
              "costo AS precioCosto, descuento1 AS descuento, base AS "
              "baseProducto, "
              "tipoIva, totalbase AS baseLinea, iva, re, pvp "
              "FROM lineaspedido_tmp WHERE (idPedido = :idPed OR idPedido = "
              ":nPed) ORDER BY id ASC");
          qLineas.bindValue(":idPed", QString::number(idPed));
          qLineas.bindValue(":nPed", numPed);

          QJsonArray lineasArray;
          double sumaBase = 0.0, sumaIva = 0.0, sumaRe = 0.0, sumaTotal = 0.0;
          double sumaUnidades = 0.0;
          int conteoLineas = 0;
          bool pedidoContieneProducto = producto.isEmpty();

          if (!qLineas.exec()) {
            qDebug() << "toolConsultarPedidos lineaspedido_tmp error en"
                     << connName << ":" << qLineas.lastError().text();
          } else {
            while (qLineas.next()) {
              conteoLineas++;
              QString codArt = qLineas.value("cod").toString();
              QString descArt = qLineas.value("descripcion").toString();
              double cant = qLineas.value("cantidad").toDouble();
              double bonif = qLineas.value("bonificacion").toDouble();
              double costo = qLineas.value("precioCosto").toDouble();
              double desc = qLineas.value("descuento").toDouble();
              double baseL = qLineas.value("baseLinea").toDouble();
              double ivaL = qLineas.value("iva").toDouble();
              double reL = qLineas.value("re").toDouble();
              double pvpArt = qLineas.value("pvp").toDouble();

              if (!producto.isEmpty()) {
                if (descArt.contains(producto, Qt::CaseInsensitive) ||
                    codArt.contains(producto, Qt::CaseInsensitive)) {
                  pedidoContieneProducto = true;
                }
              }

              sumaUnidades += (cant + bonif);
              sumaBase += baseL;
              sumaIva += ivaL;
              sumaRe += reL;
              sumaTotal += (baseL + ivaL + reL);

              if (incluirLineas) {
                QJsonObject lItem;
                lItem["codigo"] = codArt;
                lItem["producto"] = descArt;
                lItem["unidades"] = cant;
                if (bonif > 0)
                  lItem["bonificacion"] = bonif;
                lItem["precio_coste"] = QString::number(costo, 'f', 2) + " €";
                if (desc > 0)
                  lItem["descuento_porcentaje"] =
                      QString::number(desc, 'f', 1) + " %";
                lItem["base_imponible"] = QString::number(baseL, 'f', 2) + " €";
                lItem["pvp"] = QString::number(pvpArt, 'f', 2) + " €";
                QString loteArt = qLineas.value("lote").toString();
                if (!loteArt.isEmpty())
                  lItem["lote"] = loteArt;
                QString fcArt = qLineas.value("fecha_cad").toString();
                if (!fcArt.isEmpty())
                  lItem["caducidad"] = fcArt;
                lineasArray.append(lItem);
              }
            }
          }

          // Si se filtró por producto y este pedido no lo contiene, descartar
          if (!pedidoContieneProducto) {
            continue;
          }

          QJsonObject pedObj;
          pedObj["id_interno"] = idPed;
          pedObj["numero_pedido"] =
              numPed.isEmpty() ? QString::number(idPed) : numPed;
          pedObj["tienda"] = nombreTienda;
          pedObj["proveedor"] = provNom;
          pedObj["fecha"] = fPed;
          pedObj["estado"] = "Sin Aceptar / En Preparación";
          pedObj["total_lineas"] = conteoLineas;
          pedObj["total_unidades"] = sumaUnidades;
          pedObj["base_imponible"] = QString::number(sumaBase, 'f', 2) + " €";
          pedObj["total_iva"] = QString::number(sumaIva, 'f', 2) + " €";
          pedObj["total_re"] = QString::number(sumaRe, 'f', 2) + " €";
          pedObj["total_pedido"] = QString::number(sumaTotal, 'f', 2) + " €";
          if (!notas.isEmpty())
            pedObj["notas"] = notas;
          if (incluirLineas)
            pedObj["articulos"] = lineasArray;

          importeTotalGlobal += sumaTotal;
          arrayPendientes.append(pedObj);
        }
      } else {
        qDebug() << "toolConsultarPedidos albaranes_tmp error en" << connName
                 << ":" << q.lastError().text();
      }
    }
  }

  // ─────────────────────────────────────────────────────────────────────────
  // 2. Consultar Pedidos Aceptados / Procesados (pedidos_nube o pedidos local)
  // ─────────────────────────────────────────────────────────────────────────
  if (consultarAceptados) {
    bool consultadoNubeAcep = false;

    // Opción A: Consultar en la base de datos de la Nube si está activa
    if (QSqlDatabase::contains(SyncManager::CONEXION_NUBE) &&
        QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen()) {
      QSqlDatabase dbNube = QSqlDatabase::database(SyncManager::CONEXION_NUBE);
      int idTiendaFiltro = resolverIdTiendaFiltro(tiendaFiltro);

      QStringList docsMatchingNube;
      QList<QPair<int, int>> pedidosMatchingNube; // (id_tienda, id_local)
      if (!producto.isEmpty()) {
        QStringList escapedCodigos;
        for (const QString &c : codigosArticulo)
          escapedCodigos.append("'" + c + "'");

        QSqlQuery qFiltro(dbNube);
        QString sqlFiltro =
            QString("SELECT DISTINCT id_tienda, id_local, nDocumento FROM "
                    "lineaspedido_nube WHERE (cod IN (%1) "
                    "OR LOWER(descripcion) LIKE :desc) ")
                .arg(escapedCodigos.join(","));
        if (idTiendaFiltro > 0) {
          sqlFiltro += QString("AND id_tienda = %1 ").arg(idTiendaFiltro);
        }
        sqlFiltro += "ORDER BY id_local DESC LIMIT 100";
        qFiltro.prepare(sqlFiltro);
        qFiltro.bindValue(":desc", "%" + producto.toLower() + "%");
        if (qFiltro.exec()) {
          while (qFiltro.next()) {
            int tId = qFiltro.value("id_tienda").toInt();
            int lId = qFiltro.value("id_local").toInt();
            QString d = qFiltro.value("nDocumento").toString().trimmed();
            pedidosMatchingNube.append(qMakePair(tId, lId));
            if (!d.isEmpty() && !docsMatchingNube.contains("'" + d + "'")) {
              docsMatchingNube.append("'" + d + "'");
            }
          }
        }
      }

      if (!producto.isEmpty() && docsMatchingNube.isEmpty() &&
          pedidosMatchingNube.isEmpty()) {
        // No hay compras registradas con este producto en la nube
        consultadoNubeAcep = true;
      } else {
        QString sql =
            "SELECT p.id_tienda, p.id_local, COALESCE(t.nombre, CONCAT('Tienda "
            "', p.id_tienda)) AS nombre_tienda, "
            "p.idProveedor, COALESCE(pr.nombre, 'Sin Proveedor') AS "
            "nombre_proveedor, "
            "p.npedido, DATE_FORMAT(p.fechaPedido, '%Y-%m-%d') AS fecha_ped, "
            "p.nLineas, p.nArticulos, p.descuento, p.totalbase, p.totaliva, "
            "p.totalre, p.total, "
            "p.nFactura, COALESCE(p.notas, '') AS notas "
            "FROM pedidos_nube p "
            "LEFT JOIN proveedores pr ON p.idProveedor = pr.idProveedor "
            "LEFT JOIN tiendas t ON p.id_tienda = t.id "
            "WHERE 1=1 ";

        if (idTiendaFiltro > 0) {
          sql += QString("AND p.id_tienda = %1 ").arg(idTiendaFiltro);
        }
        if (!proveedor.isEmpty()) {
          sql +=
              "AND (LOWER(pr.nombre) LIKE :prov OR p.idProveedor = :idProv) ";
        }
        if (!idPedidoFiltro.isEmpty()) {
          sql += "AND (p.id_local = :idPed OR p.npedido LIKE :nPed OR "
                 "p.nFactura LIKE :nFact) ";
        }
        if (!fechaI.isEmpty()) {
          sql += "AND p.fechaPedido >= :f1 ";
        }
        if (!fechaF.isEmpty()) {
          sql += "AND p.fechaPedido <= :f2 ";
        }
        if (!docsMatchingNube.isEmpty() || !pedidosMatchingNube.isEmpty()) {
          QStringList orParts;
          if (!docsMatchingNube.isEmpty()) {
            orParts.append(QString("(p.npedido IN (%1) OR p.nFactura IN (%1))")
                               .arg(docsMatchingNube.join(",")));
          }
          if (!pedidosMatchingNube.isEmpty()) {
            QStringList tuplePairs;
            for (const auto &pair : pedidosMatchingNube) {
              tuplePairs.append(
                  QString("(%1, %2)").arg(pair.first).arg(pair.second));
            }
            orParts.append(QString("(p.id_tienda, p.id_local) IN (%1)")
                               .arg(tuplePairs.join(",")));
          }
          sql += QString("AND (%1) ").arg(orParts.join(" OR "));
        }
        sql += QString(" ORDER BY p.fechaPedido DESC, p.id_local DESC LIMIT %1")
                   .arg(limite);

        QSqlQuery q(dbNube);
        q.prepare(sql);
        if (!proveedor.isEmpty()) {
          q.bindValue(":prov", "%" + proveedor.toLower() + "%");
          q.bindValue(":idProv", proveedor.toInt());
        }
        if (!idPedidoFiltro.isEmpty()) {
          q.bindValue(":idPed", idPedidoFiltro.toInt());
          q.bindValue(":nPed", "%" + idPedidoFiltro + "%");
          q.bindValue(":nFact", "%" + idPedidoFiltro + "%");
        }
        if (!fechaI.isEmpty())
          q.bindValue(":f1", fechaI);
        if (!fechaF.isEmpty())
          q.bindValue(":f2", fechaF);

        if (q.exec()) {
          consultadoNubeAcep = true;
          while (q.next()) {
            int idTienda = q.value("id_tienda").toInt();
            int idLocal = q.value("id_local").toInt();
            QString provNom = q.value("nombre_proveedor").toString();
            QString numPed = q.value("npedido").toString();
            QString fPed = q.value("fecha_ped").toString();
            double totalPed = q.value("total").toDouble();
            double basePed = q.value("totalbase").toDouble();
            double ivaPed = q.value("totaliva").toDouble();
            double rePed = q.value("totalre").toDouble();
            int nArt = q.value("nArticulos").toInt();
            int nLin = q.value("nLineas").toInt();
            QString nFact = q.value("nFactura").toString();
            QString notas = q.value("notas").toString();
            QString tiendaNombre = q.value("nombre_tienda").toString();

            QJsonArray lineasArray;
            bool pedidoContieneProducto = producto.isEmpty();

            if (incluirLineas || !producto.isEmpty()) {
              QString sqlL =
                  "SELECT cod, descripcion, cantidad, bonificacion, lote, "
                  "COALESCE(DATE_FORMAT(fc, '%Y-%m-%d'), fc, '') AS fecha_cad, "
                  "costo AS precioCosto, descuento1 AS descuento, base AS "
                  "baseProducto, "
                  "tipoIva, totalbase AS baseLinea, iva, re, pvp "
                  "FROM lineaspedido_nube WHERE id_tienda = :tId AND "
                  "(nDocumento = :doc";
              if (!nFact.trimmed().isEmpty()) {
                sqlL += " OR nDocumento = :nFact";
              }
              sqlL += ") ORDER BY id_local ASC";

              QSqlQuery qLineas(dbNube);
              qLineas.prepare(sqlL);
              qLineas.bindValue(":tId", idTienda);
              qLineas.bindValue(":doc", numPed);
              if (!nFact.trimmed().isEmpty()) {
                qLineas.bindValue(":nFact", nFact);
              }

              if (qLineas.exec()) {
                while (qLineas.next()) {
                  QString codArt = qLineas.value("cod").toString();
                  QString descArt = qLineas.value("descripcion").toString();
                  double cant = qLineas.value("cantidad").toDouble();
                  double bonif = qLineas.value("bonificacion").toDouble();
                  double costo = qLineas.value("precioCosto").toDouble();
                  double desc = qLineas.value("descuento").toDouble();
                  double baseL = qLineas.value("baseLinea").toDouble();
                  double pvpArt = qLineas.value("pvp").toDouble();

                  if (!producto.isEmpty()) {
                    if (descArt.contains(producto, Qt::CaseInsensitive) ||
                        codArt.contains(producto, Qt::CaseInsensitive)) {
                      pedidoContieneProducto = true;
                    }
                  }

                  if (incluirLineas) {
                    QJsonObject lItem;
                    lItem["codigo"] = codArt;
                    lItem["producto"] = descArt;
                    lItem["unidades"] = cant;
                    if (bonif > 0)
                      lItem["bonificacion"] = bonif;
                    lItem["precio_coste"] =
                        QString::number(costo, 'f', 2) + " €";
                    if (desc > 0)
                      lItem["descuento_porcentaje"] =
                          QString::number(desc, 'f', 1) + " %";
                    lItem["base_imponible"] =
                        QString::number(baseL, 'f', 2) + " €";
                    lItem["pvp"] = QString::number(pvpArt, 'f', 2) + " €";
                    QString loteArt = qLineas.value("lote").toString();
                    if (!loteArt.isEmpty())
                      lItem["lote"] = loteArt;
                    QString fcArt = qLineas.value("fecha_cad").toString();
                    if (!fcArt.isEmpty())
                      lItem["caducidad"] = fcArt;
                    lineasArray.append(lItem);
                  }
                }
              }
            }

            if (!pedidoContieneProducto)
              continue;

            QJsonObject pedObj;
            pedObj["id_interno"] = idLocal;
            pedObj["numero_pedido"] = numPed;
            if (!nFact.isEmpty() && nFact != "0")
              pedObj["factura_asociada"] = nFact;
            pedObj["tienda"] = tiendaNombre;
            pedObj["proveedor"] = provNom;
            pedObj["fecha"] = fPed;
            pedObj["estado"] = "Aceptado / Procesado (Histórico)";
            pedObj["total_lineas"] = (nLin > 0 ? nLin : lineasArray.size());
            pedObj["total_unidades"] = (nArt > 0 ? nArt : lineasArray.size());
            pedObj["base_imponible"] = QString::number(basePed, 'f', 2) + " €";
            pedObj["total_iva"] = QString::number(ivaPed, 'f', 2) + " €";
            pedObj["total_re"] = QString::number(rePed, 'f', 2) + " €";
            pedObj["total_pedido"] = QString::number(totalPed, 'f', 2) + " €";
            if (!notas.isEmpty())
              pedObj["notas"] = notas;
            if (incluirLineas)
              pedObj["articulos"] = lineasArray;

            importeTotalGlobal += totalPed;
            arrayAceptados.append(pedObj);
          }
        }
      }
    }

    // Opción B: Fallback a consultar bases de datos locales/remotas
    if (!consultadoNubeAcep) {
      for (const QString &connName : conexiones) {
        if (!QSqlDatabase::contains(connName) ||
            !QSqlDatabase::database(connName).isOpen()) {
          continue;
        }

        QSqlDatabase db = QSqlDatabase::database(connName);
        QString nombreTienda =
            (connName == "DB" || (conf && connName == conf->getConexionLocal()))
                ? "Tienda Local"
                : connName;

        // Optimización: si se busca por producto, buscar directamente por
        // código indexado en lineaspedido
        QStringList docsMatching;
        if (!producto.isEmpty()) {
          QStringList escapedCodigos;
          for (const QString &c : codigosArticulo)
            escapedCodigos.append("'" + c + "'");

          QSqlQuery qFiltro(db);
          QString sqlFiltro =
              QString(
                  "SELECT DISTINCT nDocumento FROM lineaspedido WHERE cod IN "
                  "(%1) "
                  "OR LOWER(descripcion) LIKE :desc ORDER BY id DESC LIMIT 50")
                  .arg(escapedCodigos.join(","));
          qFiltro.prepare(sqlFiltro);
          qFiltro.bindValue(":desc", "%" + producto.toLower() + "%");
          if (qFiltro.exec()) {
            while (qFiltro.next()) {
              QString d = qFiltro.value(0).toString().trimmed();
              if (!d.isEmpty())
                docsMatching.append("'" + d + "'");
            }
          }
          if (docsMatching.isEmpty()) {
            // No hay compras con este producto en esta tienda
            continue;
          }
        }

        QString sql =
            "SELECT p.id, p.idProveedor, COALESCE(pr.nombre, 'Sin Proveedor') "
            "AS nombre_proveedor, "
            "p.npedido, "
            "COALESCE(DATE_FORMAT(p.fechaPedido, '%Y-%m-%d'), p.fechaPedido, "
            "'') AS fecha_ped, "
            "p.nLineas, p.nArticulos, p.descuento, p.totalbase, p.totaliva, "
            "p.totalre, p.total, "
            "p.nFactura, COALESCE(p.notas, '') AS notas "
            "FROM pedidos p "
            "LEFT JOIN proveedores pr ON p.idProveedor = pr.idProveedor "
            "WHERE 1=1 ";

        if (!proveedor.isEmpty()) {
          sql +=
              "AND (LOWER(pr.nombre) LIKE :prov OR p.idProveedor = :idProv) ";
        }
        if (!idPedidoFiltro.isEmpty()) {
          sql += "AND (p.id = :idPed OR p.npedido LIKE :nPed OR p.nFactura "
                 "LIKE :nFact) ";
        }
        if (!fechaI.isEmpty()) {
          sql += "AND p.fechaPedido >= :f1 ";
        }
        if (!fechaF.isEmpty()) {
          sql += "AND p.fechaPedido <= :f2 ";
        }
        if (!docsMatching.isEmpty()) {
          sql += QString("AND (p.npedido IN (%1) OR p.nFactura IN (%1) OR p.id "
                         "IN (%1)) ")
                     .arg(docsMatching.join(","));
        }
        sql += QString(" ORDER BY p.id DESC LIMIT %1").arg(limite);

        QSqlQuery q(db);
        q.prepare(sql);
        if (!proveedor.isEmpty()) {
          q.bindValue(":prov", "%" + proveedor.toLower() + "%");
          q.bindValue(":idProv", proveedor.toInt());
        }
        if (!idPedidoFiltro.isEmpty()) {
          q.bindValue(":idPed", idPedidoFiltro.toInt());
          q.bindValue(":nPed", "%" + idPedidoFiltro + "%");
          q.bindValue(":nFact", "%" + idPedidoFiltro + "%");
        }
        if (!fechaI.isEmpty())
          q.bindValue(":f1", fechaI);
        if (!fechaF.isEmpty())
          q.bindValue(":f2", fechaF);

        if (q.exec()) {
          while (q.next()) {
            int idPed = q.value("id").toInt();
            int idProv = q.value("idProveedor").toInt();
            QString provNom = q.value("nombre_proveedor").toString();
            QString numPed = q.value("npedido").toString();
            QString fPed = q.value("fecha_ped").toString();
            double totalPed = q.value("total").toDouble();
            double basePed = q.value("totalbase").toDouble();
            double ivaPed = q.value("totaliva").toDouble();
            double rePed = q.value("totalre").toDouble();
            int nArt = q.value("nArticulos").toInt();
            int nLin = q.value("nLineas").toInt();
            QString nFact = q.value("nFactura").toString();
            QString notas = q.value("notas").toString();

            QJsonArray lineasArray;
            bool pedidoContieneProducto = producto.isEmpty();

            if (incluirLineas || !producto.isEmpty()) {
              QString sqlL =
                  "SELECT id, cod, descripcion, cantidad, bonificacion, lote, "
                  "COALESCE(DATE_FORMAT(fc, '%Y-%m-%d'), fc, '') AS fecha_cad, "
                  "costo AS precioCosto, descuento1 AS descuento, base AS "
                  "baseProducto, "
                  "tipoIva, totalbase AS baseLinea, iva, re, pvp "
                  "FROM lineaspedido WHERE (nDocumento = :doc";
              if (!nFact.trimmed().isEmpty() && nFact != numPed) {
                sqlL += " OR nDocumento = :nFact";
              }
              sqlL += " OR nDocumento = :idPedStr) ";
              if (idProv > 0) {
                sqlL += "AND idProveedor = :prov ";
              }
              sqlL += "ORDER BY id ASC";

              QSqlQuery qLineas(db);
              qLineas.prepare(sqlL);
              qLineas.bindValue(":doc", numPed);
              if (!nFact.trimmed().isEmpty() && nFact != numPed) {
                qLineas.bindValue(":nFact", nFact);
              }
              qLineas.bindValue(":idPedStr", QString::number(idPed));
              if (idProv > 0) {
                qLineas.bindValue(":prov", idProv);
              }

              if (!qLineas.exec()) {
                qDebug() << "toolConsultarPedidos lineaspedido error en"
                         << connName << ":" << qLineas.lastError().text();
              } else {
                while (qLineas.next()) {
                  QString codArt = qLineas.value("cod").toString();
                  QString descArt = qLineas.value("descripcion").toString();
                  double cant = qLineas.value("cantidad").toDouble();
                  double bonif = qLineas.value("bonificacion").toDouble();
                  double costo = qLineas.value("precioCosto").toDouble();
                  double desc = qLineas.value("descuento").toDouble();
                  double baseL = qLineas.value("baseLinea").toDouble();
                  double pvpArt = qLineas.value("pvp").toDouble();

                  if (!producto.isEmpty()) {
                    if (descArt.contains(producto, Qt::CaseInsensitive) ||
                        codArt.contains(producto, Qt::CaseInsensitive)) {
                      pedidoContieneProducto = true;
                    }
                  }

                  if (incluirLineas) {
                    QJsonObject lItem;
                    lItem["codigo"] = codArt;
                    lItem["producto"] = descArt;
                    lItem["unidades"] = cant;
                    if (bonif > 0)
                      lItem["bonificacion"] = bonif;
                    lItem["precio_coste"] =
                        QString::number(costo, 'f', 2) + " €";
                    if (desc > 0)
                      lItem["descuento_porcentaje"] =
                          QString::number(desc, 'f', 1) + " %";
                    lItem["base_imponible"] =
                        QString::number(baseL, 'f', 2) + " €";
                    lItem["pvp"] = QString::number(pvpArt, 'f', 2) + " €";
                    QString loteArt = qLineas.value("lote").toString();
                    if (!loteArt.isEmpty())
                      lItem["lote"] = loteArt;
                    QString fcArt = qLineas.value("fecha_cad").toString();
                    if (!fcArt.isEmpty())
                      lItem["caducidad"] = fcArt;
                    lineasArray.append(lItem);
                  }
                }
              }
            }

            if (!pedidoContieneProducto) {
              continue;
            }

            QJsonObject pedObj;
            pedObj["id_interno"] = idPed;
            pedObj["numero_pedido"] = numPed;
            if (!nFact.isEmpty() && nFact != "0")
              pedObj["factura_asociada"] = nFact;
            pedObj["tienda"] = nombreTienda;
            pedObj["proveedor"] = provNom;
            pedObj["fecha"] = fPed;
            pedObj["estado"] = "Aceptado / Procesado (Histórico)";
            pedObj["total_lineas"] = nLin;
            pedObj["total_unidades"] = nArt;
            pedObj["base_imponible"] = QString::number(basePed, 'f', 2) + " €";
            pedObj["total_iva"] = QString::number(ivaPed, 'f', 2) + " €";
            pedObj["total_re"] = QString::number(rePed, 'f', 2) + " €";
            pedObj["total_pedido"] = QString::number(totalPed, 'f', 2) + " €";
            if (!notas.isEmpty())
              pedObj["notas"] = notas;
            if (incluirLineas)
              pedObj["articulos"] = lineasArray;

            importeTotalGlobal += totalPed;
            arrayAceptados.append(pedObj);
          }
        } else {
          qDebug() << "toolConsultarPedidos pedidos error en" << connName << ":"
                   << q.lastError().text();
        }
      }
    }
  }

  // Reordenar globalmente por fecha descendente e id descendente para que el
  // pedido más reciente de TODAS las tiendas aparezca primero
  if (arrayAceptados.size() > 1) {
    QList<QJsonObject> listaOrdenada;
    listaOrdenada.reserve(arrayAceptados.size());
    for (const QJsonValue &v : arrayAceptados) {
      listaOrdenada.append(v.toObject());
    }
    std::sort(listaOrdenada.begin(), listaOrdenada.end(),
              [](const QJsonObject &o1, const QJsonObject &o2) {
                QString f1 = o1.value("fecha").toString();
                QString f2 = o2.value("fecha").toString();
                if (f1 != f2)
                  return f1 > f2; // Fecha más reciente primero
                return o1.value("id_interno").toInt() >
                       o2.value("id_interno").toInt();
              });
    if (esPeticionDeUnSoloRegistro(userText, args) &&
        !listaOrdenada.isEmpty()) {
      listaOrdenada = {listaOrdenada.first()};
    }
    arrayAceptados = QJsonArray();
    for (const QJsonObject &obj : listaOrdenada) {
      arrayAceptados.append(obj);
    }
  }

  res["tipo_resultado"] = "pedidos_proveedores";
  res["filtro_estado"] = estado;
  if (!proveedor.isEmpty())
    res["filtro_proveedor"] = proveedor;
  if (!producto.isEmpty())
    res["filtro_producto"] = producto;
  if (!fechaI.isEmpty())
    res["filtro_fecha_inicio"] = fechaI;
  if (!fechaF.isEmpty())
    res["filtro_fecha_fin"] = fechaF;
  if (consultarPendientes && !consultarAceptados) {
    res["total_pedidos_encontrados"] = arrayPendientes.size();
    res["total_pedidos_pendientes"] = arrayPendientes.size();
    res["pedidos_sin_aceptar_pendientes"] = arrayPendientes;
  } else if (consultarAceptados && !consultarPendientes) {
    res["total_pedidos_encontrados"] = arrayAceptados.size();
    res["total_pedidos_aceptados"] = arrayAceptados.size();
    res["pedidos_aceptados_procesados"] = arrayAceptados;
  } else {
    res["total_pedidos_encontrados"] =
        arrayPendientes.size() + arrayAceptados.size();
    res["total_pedidos_pendientes"] = arrayPendientes.size();
    res["total_pedidos_aceptados"] = arrayAceptados.size();
    res["pedidos_sin_aceptar_pendientes"] = arrayPendientes;
    res["pedidos_aceptados_procesados"] = arrayAceptados;
  }
  res["importe_total_acumulado"] =
      QString::number(importeTotalGlobal, 'f', 2) + " €";

  return res;
}

/**
 * @brief Consulta la lista de usuarios / empleados registrados en el sistema y
 * sus roles.
 */
QJsonObject AsistenteIA::toolConsultarUsuarios(const QJsonObject &args) {
  QString filtro = args.value("filtro").toString().trimmed();
  if (filtro.isEmpty())
    filtro = args.value("usuario").toString().trimmed();
  if (filtro.isEmpty())
    filtro = args.value("nombre").toString().trimmed();

  int rolFiltro = args.value("rol").toInt(-1);
  int limite = args.value("limite").toInt(50);
  if (limite <= 0)
    limite = 50;

  QJsonObject res;
  QJsonArray arrayUsuarios;

  // Validación de permisos de acceso al directorio de usuarios del sistema
  if (conf && conf->permisos() && !conf->permisos()->tiene("usuarios")) {
    res["error"] = "Permiso denegado: El usuario activo no tiene autorización "
                   "para consultar los usuarios del sistema.";
    return res;
  }

  QSqlDatabase db =
      QSqlDatabase::database(conf ? conf->getConexionLocal() : "DB");
  if (!db.isOpen()) {
    res["error"] = "No se puede acceder a la base de datos de usuarios.";
    return res;
  }

  QString sql = "SELECT id, nombre, usuario, rol FROM usuarios WHERE 1=1 ";
  if (!filtro.isEmpty()) {
    sql += "AND (LOWER(nombre) LIKE :filtro OR LOWER(usuario) LIKE :filtro2 OR "
           "id = :idFiltro) ";
  }
  if (rolFiltro >= 0) {
    sql += "AND rol = :rol ";
  }
  sql += QString("ORDER BY id ASC LIMIT %1").arg(limite);

  QSqlQuery q(db);
  q.prepare(sql);
  if (!filtro.isEmpty()) {
    q.bindValue(":filtro", "%" + filtro.toLower() + "%");
    q.bindValue(":filtro2", "%" + filtro.toLower() + "%");
    q.bindValue(":idFiltro", filtro.toInt());
  }
  if (rolFiltro >= 0) {
    q.bindValue(":rol", rolFiltro);
  }

  if (q.exec()) {
    while (q.next()) {
      QJsonObject uObj;
      int id = q.value("id").toInt();
      QString nombre = q.value("nombre").toString();
      QString usuario = q.value("usuario").toString();
      int rol = q.value("rol").toInt();

      QString nombreRol;
      if (rol == 0)
        nombreRol = "Administrador";
      else if (rol == 1)
        nombreRol = "Encargado / Supervisor";
      else if (rol == 2)
        nombreRol = "Cajero / Vendedor";
      else
        nombreRol = QString("Rol %1").arg(rol);

      uObj["id"] = id;
      uObj["nombre"] = nombre;
      uObj["usuario"] = usuario;
      uObj["rol_id"] = rol;
      uObj["nombre_rol"] = nombreRol;

      arrayUsuarios.append(uObj);
    }
  } else {
    qDebug() << "toolConsultarUsuarios error:" << q.lastError().text();
    res["error"] =
        "Error al consultar la tabla de usuarios: " + q.lastError().text();
    return res;
  }

  res["tipo_resultado"] = "listado_usuarios";
  res["total_usuarios"] = arrayUsuarios.size();
  res["usuarios"] = arrayUsuarios;
  if (!filtro.isEmpty())
    res["filtro_aplicado"] = filtro;

  return res;
}

/**
 * @brief Consulta las ventas, tickets y rendimiento por usuario/vendedor o
 * genera ranking comparativo entre empleados (optimizado para nube).
 */
QJsonObject AsistenteIA::toolVentasPorUsuario(const QJsonObject &args) {
  // Validación de permisos de estadísticas de ventas
  if (conf && conf->permisos() && !conf->permisos()->tiene("estadisticas")) {
    QJsonObject res;
    res["error"] = "Permiso denegado: El usuario activo no tiene autorización "
                   "para consultar estadísticas de ventas por usuario.";
    return res;
  }

  QString usuarioFiltro = args.value("usuario").toString().trimmed();
  if (usuarioFiltro.isEmpty())
    usuarioFiltro = args.value("vendedor").toString().trimmed();
  if (usuarioFiltro.isEmpty())
    usuarioFiltro = args.value("empleado").toString().trimmed();

  QString fechaI = args.value("fecha_inicio").toString().trimmed();
  if (fechaI.isEmpty())
    fechaI = args.value("fecha").toString().trimmed();
  QString fechaF = args.value("fecha_fin").toString().trimmed();

  // Normalizar formato "yyyy-MM" si el modelo solo pasa año y mes
  static const QRegularExpression regMes("^(\\d{4})-(\\d{2})$");
  if (regMes.match(fechaI).hasMatch()) {
    QDate dMes = QDate::fromString(fechaI + "-01", "yyyy-MM-dd");
    if (dMes.isValid()) {
      fechaI = dMes.toString("yyyy-MM-dd");
      if (fechaF.isEmpty()) {
        fechaF = QDate(dMes.year(), dMes.month(), dMes.daysInMonth())
                     .toString("yyyy-MM-dd");
      }
    }
  }
  if (regMes.match(fechaF).hasMatch()) {
    QDate dMes = QDate::fromString(fechaF + "-01", "yyyy-MM-dd");
    if (dMes.isValid()) {
      fechaF = QDate(dMes.year(), dMes.month(), dMes.daysInMonth())
                   .toString("yyyy-MM-dd");
    }
  }

  QString tiendaFiltro = args.value("tienda").toString().trimmed();
  if (tiendaFiltro.isEmpty())
    tiendaFiltro = "todas";

  int idTiendaFiltro = resolverIdTiendaFiltro(tiendaFiltro);

  QString agruparPor = args.value("agrupar_por").toString().trimmed().toLower();
  if (agruparPor.isEmpty()) {
    if (usuarioFiltro.isEmpty() ||
        usuarioFiltro.contains("toda", Qt::CaseInsensitive) ||
        usuarioFiltro.contains("ranking", Qt::CaseInsensitive)) {
      agruparPor = "ranking";
    } else {
      agruparPor = "dia";
    }
  }

  // Cargar mapa de usuarios: ID/username -> Nombre real
  QMap<QString, QString> mapaNombres;
  QSqlDatabase dbLocal =
      QSqlDatabase::database(conf ? conf->getConexionLocal() : "DB");
  if (dbLocal.isOpen()) {
    QSqlQuery qU("SELECT id, nombre, usuario FROM usuarios", dbLocal);
    while (qU.next()) {
      QString idStr = qU.value("id").toString();
      QString nom = qU.value("nombre").toString();
      QString uNom = qU.value("usuario").toString();
      mapaNombres[idStr] = nom;
      mapaNombres[uNom] = nom;
      mapaNombres[nom] = nom;
    }
  }

  // Resolver ID de usuario si se especificó nombre
  QString targetUsuarioId = usuarioFiltro;
  if (!usuarioFiltro.isEmpty() && usuarioFiltro != "todos" &&
      !usuarioFiltro.contains("toda", Qt::CaseInsensitive)) {
    for (auto it = mapaNombres.begin(); it != mapaNombres.end(); ++it) {
      if (it.value().compare(usuarioFiltro, Qt::CaseInsensitive) == 0 ||
          it.key().compare(usuarioFiltro, Qt::CaseInsensitive) == 0) {
        targetUsuarioId = it.key();
        break;
      }
    }
  }

  double granTotalVentas = 0.0;
  int granTotalTickets = 0;

  struct Agregado {
    double ventas = 0.0;
    int numTickets = 0;
    QString nombreExtra;
  };
  QMap<QString, Agregado> datosAgrupados;
  bool consultadoNube = false;

  // 1. Si la nube está disponible, consultar tickets_nube directamente
  if (QSqlDatabase::contains(SyncManager::CONEXION_NUBE) &&
      QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen()) {
    QSqlDatabase dbNube = QSqlDatabase::database(SyncManager::CONEXION_NUBE);
    QString sql;
    if (agruparPor == "ranking") {
      sql = "SELECT usuario, SUM(total) AS tot, COUNT(*) AS cnt FROM "
            "tickets_nube WHERE 1=1 ";
    } else if (agruparPor == "mes") {
      sql = "SELECT DATE_FORMAT(fecha, '%Y-%m') AS periodo, SUM(total) AS tot, "
            "COUNT(*) AS cnt FROM tickets_nube WHERE 1=1 ";
    } else if (agruparPor == "horas") {
      sql = "SELECT HOUR(hora) AS periodo, SUM(total) AS tot, COUNT(*) AS cnt "
            "FROM tickets_nube WHERE 1=1 ";
    } else if (agruparPor == "dia_semana") {
      sql = "SELECT DAYOFWEEK(fecha) AS periodo, SUM(total) AS tot, COUNT(*) "
            "AS cnt FROM tickets_nube WHERE 1=1 ";
    } else { // "dia"
      sql = "SELECT DATE_FORMAT(fecha, '%Y-%m-%d') AS periodo, SUM(total) AS "
            "tot, COUNT(*) AS cnt FROM tickets_nube WHERE 1=1 ";
    }

    if (idTiendaFiltro > 0)
      sql += QString("AND id_tienda = %1 ").arg(idTiendaFiltro);
    if (!targetUsuarioId.isEmpty() && targetUsuarioId != "todos" &&
        agruparPor != "ranking") {
      sql += "AND (usuario = :u OR usuario = :u2) ";
    }
    if (!fechaI.isEmpty())
      sql += "AND fecha >= :f1 ";
    if (!fechaF.isEmpty())
      sql += "AND fecha <= :f2 ";

    if (agruparPor == "ranking")
      sql += "GROUP BY usuario ORDER BY tot DESC";
    else if (agruparPor == "mes")
      sql += "GROUP BY periodo ORDER BY periodo DESC";
    else if (agruparPor == "horas")
      sql += "GROUP BY periodo ORDER BY periodo ASC";
    else if (agruparPor == "dia_semana")
      sql += "GROUP BY periodo ORDER BY periodo ASC";
    else
      sql += "GROUP BY periodo ORDER BY periodo DESC";

    QSqlQuery q(dbNube);
    q.prepare(sql);
    if (!targetUsuarioId.isEmpty() && targetUsuarioId != "todos" &&
        agruparPor != "ranking") {
      q.bindValue(":u", targetUsuarioId);
      q.bindValue(":u2", usuarioFiltro);
    }
    if (!fechaI.isEmpty())
      q.bindValue(":f1", fechaI);
    if (!fechaF.isEmpty())
      q.bindValue(":f2", fechaF);

    if (q.exec()) {
      consultadoNube = true;
      while (q.next()) {
        QString clave = q.value(0).toString();
        double tot = q.value(1).toDouble();
        int cnt = q.value(2).toInt();

        datosAgrupados[clave].ventas += tot;
        datosAgrupados[clave].numTickets += cnt;
        granTotalVentas += tot;
        granTotalTickets += cnt;
      }
    }
  }

  if (!consultadoNube) {
    QStringList conexiones = resolverConexiones(tiendaFiltro);
    for (const QString &connName : conexiones) {
      if (!QSqlDatabase::contains(connName) ||
          !QSqlDatabase::database(connName).isOpen())
        continue;
      QSqlDatabase db = QSqlDatabase::database(connName);

      QString sql;
      if (agruparPor == "ranking") {
        sql =
            QString("SELECT usuario, SUM(total) AS tot, COUNT(*) AS cnt FROM ("
                    "  SELECT usuario, fecha, total FROM tickets WHERE 1=1 ") +
            (fechaI.isEmpty() ? "" : " AND fecha >= :f1 ") +
            (fechaF.isEmpty() ? "" : " AND fecha <= :f2 ") + " UNION ALL " +
            "  SELECT usuario, fecha, total FROM ticketss WHERE 1=1 " +
            (fechaI.isEmpty() ? "" : " AND fecha >= :f1_b ") +
            (fechaF.isEmpty() ? "" : " AND fecha <= :f2_b ") +
            ") AS v GROUP BY usuario";
      } else if (agruparPor == "mes") {
        sql =
            QString("SELECT DATE_FORMAT(fecha, '%Y-%m') AS periodo, SUM(total) "
                    "AS tot, COUNT(*) AS cnt FROM ("
                    "  SELECT usuario, fecha, total FROM tickets WHERE 1=1 ") +
            (targetUsuarioId.isEmpty() || targetUsuarioId == "todos"
                 ? ""
                 : " AND (usuario = :u OR usuario = :u2) ") +
            (fechaI.isEmpty() ? "" : " AND fecha >= :f1 ") +
            (fechaF.isEmpty() ? "" : " AND fecha <= :f2 ") + " UNION ALL " +
            "  SELECT usuario, fecha, total FROM ticketss WHERE 1=1 " +
            (targetUsuarioId.isEmpty() || targetUsuarioId == "todos"
                 ? ""
                 : " AND (usuario = :u_b OR usuario = :u2_b) ") +
            (fechaI.isEmpty() ? "" : " AND fecha >= :f1_b ") +
            (fechaF.isEmpty() ? "" : " AND fecha <= :f2_b ") +
            ") AS v GROUP BY periodo ORDER BY periodo DESC";
      } else if (agruparPor == "horas") {
        sql = QString("SELECT HOUR(hora) AS periodo, SUM(total) AS tot, "
                      "COUNT(*) AS cnt FROM ("
                      "  SELECT usuario, fecha, hora, total FROM tickets WHERE "
                      "1=1 ") +
              (targetUsuarioId.isEmpty() || targetUsuarioId == "todos"
                   ? ""
                   : " AND (usuario = :u OR usuario = :u2) ") +
              (fechaI.isEmpty() ? "" : " AND fecha >= :f1 ") +
              (fechaF.isEmpty() ? "" : " AND fecha <= :f2 ") + " UNION ALL " +
              "  SELECT usuario, fecha, hora, total FROM ticketss WHERE 1=1 " +
              (targetUsuarioId.isEmpty() || targetUsuarioId == "todos"
                   ? ""
                   : " AND (usuario = :u_b OR usuario = :u2_b) ") +
              (fechaI.isEmpty() ? "" : " AND fecha >= :f1_b ") +
              (fechaF.isEmpty() ? "" : " AND fecha <= :f2_b ") +
              ") AS v GROUP BY periodo ORDER BY periodo ASC";
      } else if (agruparPor == "dia_semana") {
        sql =
            QString("SELECT DAYOFWEEK(fecha) AS periodo, SUM(total) AS tot, "
                    "COUNT(*) AS cnt FROM ("
                    "  SELECT usuario, fecha, total FROM tickets WHERE 1=1 ") +
            (targetUsuarioId.isEmpty() || targetUsuarioId == "todos"
                 ? ""
                 : " AND (usuario = :u OR usuario = :u2) ") +
            (fechaI.isEmpty() ? "" : " AND fecha >= :f1 ") +
            (fechaF.isEmpty() ? "" : " AND fecha <= :f2 ") + " UNION ALL " +
            "  SELECT usuario, fecha, total FROM ticketss WHERE 1=1 " +
            (targetUsuarioId.isEmpty() || targetUsuarioId == "todos"
                 ? ""
                 : " AND (usuario = :u_b OR usuario = :u2_b) ") +
            (fechaI.isEmpty() ? "" : " AND fecha >= :f1_b ") +
            (fechaF.isEmpty() ? "" : " AND fecha <= :f2_b ") +
            ") AS v GROUP BY periodo ORDER BY periodo ASC";
      } else { // "dia"
        sql =
            QString("SELECT DATE_FORMAT(fecha, '%Y-%m-%d') AS periodo, "
                    "SUM(total) AS tot, COUNT(*) AS cnt FROM ("
                    "  SELECT usuario, fecha, total FROM tickets WHERE 1=1 ") +
            (targetUsuarioId.isEmpty() || targetUsuarioId == "todos"
                 ? ""
                 : " AND (usuario = :u OR usuario = :u2) ") +
            (fechaI.isEmpty() ? "" : " AND fecha >= :f1 ") +
            (fechaF.isEmpty() ? "" : " AND fecha <= :f2 ") + " UNION ALL " +
            "  SELECT usuario, fecha, total FROM ticketss WHERE 1=1 " +
            (targetUsuarioId.isEmpty() || targetUsuarioId == "todos"
                 ? ""
                 : " AND (usuario = :u_b OR usuario = :u2_b) ") +
            (fechaI.isEmpty() ? "" : " AND fecha >= :f1_b ") +
            (fechaF.isEmpty() ? "" : " AND fecha <= :f2_b ") +
            ") AS v GROUP BY periodo ORDER BY periodo DESC";
      }

      QSqlQuery q(db);
      q.prepare(sql);
      if (!targetUsuarioId.isEmpty() && targetUsuarioId != "todos" &&
          agruparPor != "ranking") {
        q.bindValue(":u", targetUsuarioId);
        q.bindValue(":u2", usuarioFiltro);
        q.bindValue(":u_b", targetUsuarioId);
        q.bindValue(":u2_b", usuarioFiltro);
      }
      if (!fechaI.isEmpty()) {
        q.bindValue(":f1", fechaI);
        q.bindValue(":f1_b", fechaI);
      }
      if (!fechaF.isEmpty()) {
        q.bindValue(":f2", fechaF);
        q.bindValue(":f2_b", fechaF);
      }

      if (q.exec()) {
        while (q.next()) {
          QString clave = q.value(0).toString();
          double tot = q.value(1).toDouble();
          int cnt = q.value(2).toInt();

          datosAgrupados[clave].ventas += tot;
          datosAgrupados[clave].numTickets += cnt;
          granTotalVentas += tot;
          granTotalTickets += cnt;
        }
      } else {
        qDebug() << "toolVentasPorUsuario error en" << connName << ":"
                 << q.lastError().text();
      }
    }
  }

  QJsonObject res;
  res["tipo_resultado"] = "ventas_por_usuario";
  res["criterio_agrupacion"] = agruparPor;
  if (!usuarioFiltro.isEmpty())
    res["usuario_consultado"] =
        mapaNombres.value(targetUsuarioId, usuarioFiltro);
  if (!fechaI.isEmpty())
    res["fecha_inicio"] = fechaI;
  if (!fechaF.isEmpty())
    res["fecha_fin"] = fechaF;
  res["total_ventas_global"] = QString::number(granTotalVentas, 'f', 2) + " €";
  res["total_tickets_global"] = granTotalTickets;

  QMap<int, QString> nombresDias = {
      {1, "Domingo"}, {2, "Lunes"},   {3, "Martes"}, {4, "Miércoles"},
      {5, "Jueves"},  {6, "Viernes"}, {7, "Sábado"}};

  QJsonArray arrayDesglose;
  if (agruparPor == "ranking") {
    struct RankingItem {
      QString userKey;
      QString nombreReal;
      double ventas;
      int tickets;
    };
    QList<RankingItem> listaRanking;
    for (auto it = datosAgrupados.begin(); it != datosAgrupados.end(); ++it) {
      RankingItem ri;
      ri.userKey = it.key();
      ri.nombreReal =
          mapaNombres.value(it.key(), QString("Usuario ID %1").arg(it.key()));
      ri.ventas = it.value().ventas;
      ri.tickets = it.value().numTickets;
      listaRanking.append(ri);
    }
    std::sort(listaRanking.begin(), listaRanking.end(),
              [](const RankingItem &a, const RankingItem &b) {
                return a.ventas > b.ventas;
              });

    int pos = 1;
    for (const RankingItem &ri : listaRanking) {
      QJsonObject item;
      item["posicion"] = pos++;
      item["usuario_id"] = ri.userKey;
      item["nombre_empleado"] = ri.nombreReal;
      item["total_ventas"] = QString::number(ri.ventas, 'f', 2) + " €";
      item["numero_tickets"] = ri.tickets;
      double promedio = (ri.tickets > 0) ? (ri.ventas / ri.tickets) : 0.0;
      item["ticket_promedio"] = QString::number(promedio, 'f', 2) + " €";
      double porcentaje =
          (granTotalVentas > 0) ? ((ri.ventas / granTotalVentas) * 100.0) : 0.0;
      item["porcentaje_del_total"] = QString::number(porcentaje, 'f', 1) + " %";
      arrayDesglose.append(item);
    }
    res["ranking_vendedores"] = arrayDesglose;
  } else {
    for (auto it = datosAgrupados.begin(); it != datosAgrupados.end(); ++it) {
      QJsonObject item;
      QString etiqueta = it.key();
      if (agruparPor == "dia_semana") {
        int dNum = etiqueta.toInt();
        etiqueta = nombresDias.value(dNum, etiqueta);
      } else if (agruparPor == "horas") {
        etiqueta = QString("%1:00 h").arg(etiqueta.toInt(), 2, 10, QChar('0'));
      }
      item["periodo"] = etiqueta;
      item["ventas"] = QString::number(it.value().ventas, 'f', 2) + " €";
      item["tickets"] = it.value().numTickets;
      double promedio = (it.value().numTickets > 0)
                            ? (it.value().ventas / it.value().numTickets)
                            : 0.0;
      item["ticket_promedio"] = QString::number(promedio, 'f', 2) + " €";
      arrayDesglose.append(item);
    }
    res["desglose_temporal"] = arrayDesglose;
  }

  return res;
}

/**
 * @brief Consulta la actividad detallada de un usuario: tickets recientes y top
 * artículos vendidos (optimizado para nube).
 */
QJsonObject AsistenteIA::toolActividadUsuario(const QJsonObject &args) {
  // Validación de permisos de estadísticas o usuarios
  if (conf && conf->permisos() && !conf->permisos()->tiene("estadisticas") &&
      !conf->permisos()->tiene("usuarios")) {
    QJsonObject res;
    res["error"] = "Permiso denegado: El usuario activo no tiene autorización "
                   "para consultar el registro de actividad de usuarios.";
    return res;
  }

  QString usuarioFiltro = args.value("usuario").toString().trimmed();
  if (usuarioFiltro.isEmpty())
    usuarioFiltro = args.value("empleado").toString().trimmed();
  if (usuarioFiltro.isEmpty())
    usuarioFiltro = args.value("vendedor").toString().trimmed();

  QString fechaI = args.value("fecha_inicio").toString().trimmed();
  if (fechaI.isEmpty())
    fechaI = args.value("fecha").toString().trimmed();
  QString fechaF = args.value("fecha_fin").toString().trimmed();

  // Normalizar formato "yyyy-MM" si el modelo solo pasa año y mes
  static const QRegularExpression regMes("^(\\d{4})-(\\d{2})$");
  if (regMes.match(fechaI).hasMatch()) {
    QDate dMes = QDate::fromString(fechaI + "-01", "yyyy-MM-dd");
    if (dMes.isValid()) {
      fechaI = dMes.toString("yyyy-MM-dd");
      if (fechaF.isEmpty()) {
        fechaF = QDate(dMes.year(), dMes.month(), dMes.daysInMonth())
                     .toString("yyyy-MM-dd");
      }
    }
  }
  if (regMes.match(fechaF).hasMatch()) {
    QDate dMes = QDate::fromString(fechaF + "-01", "yyyy-MM-dd");
    if (dMes.isValid()) {
      fechaF = QDate(dMes.year(), dMes.month(), dMes.daysInMonth())
                   .toString("yyyy-MM-dd");
    }
  }

  QString tiendaFiltro = args.value("tienda").toString().trimmed();
  if (tiendaFiltro.isEmpty())
    tiendaFiltro = "todas";

  int idTiendaFiltro = resolverIdTiendaFiltro(tiendaFiltro);

  int limite = args.value("limite").toInt(20);
  if (limite <= 0)
    limite = 20;

  // Cargar mapa de usuarios
  QMap<QString, QString> mapaNombres;
  QSqlDatabase dbLocal =
      QSqlDatabase::database(conf ? conf->getConexionLocal() : "DB");
  if (dbLocal.isOpen()) {
    QSqlQuery qU("SELECT id, nombre, usuario FROM usuarios", dbLocal);
    while (qU.next()) {
      mapaNombres[qU.value("id").toString()] = qU.value("nombre").toString();
      mapaNombres[qU.value("usuario").toString()] =
          qU.value("nombre").toString();
    }
  }

  QString targetUsuarioId = usuarioFiltro;
  if (!usuarioFiltro.isEmpty()) {
    for (auto it = mapaNombres.begin(); it != mapaNombres.end(); ++it) {
      if (it.value().compare(usuarioFiltro, Qt::CaseInsensitive) == 0 ||
          it.key().compare(usuarioFiltro, Qt::CaseInsensitive) == 0) {
        targetUsuarioId = it.key();
        break;
      }
    }
  }

  QJsonArray arrayTickets;
  QMap<QString, QPair<QString, double>>
      mapProductos; // cod -> (descripcion, cantidad)
  bool consultadoNube = false;

  // 1. Si la nube está disponible, consultar tickets_nube y lineasticket_nube
  // directamente
  if (QSqlDatabase::contains(SyncManager::CONEXION_NUBE) &&
      QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen()) {
    QSqlDatabase dbNube = QSqlDatabase::database(SyncManager::CONEXION_NUBE);

    // A. Tickets recientes
    QString sqlTickets =
        "SELECT t.ticket, t.id_tienda, COALESCE(ti.nombre, CONCAT('Tienda ', "
        "t.id_tienda)) AS nombre_tienda, "
        "DATE_FORMAT(t.fecha, '%Y-%m-%d') AS fecha_str, t.hora, t.total "
        "FROM tickets_nube t "
        "LEFT JOIN tiendas ti ON t.id_tienda = ti.id "
        "WHERE 1=1 ";
    if (idTiendaFiltro > 0)
      sqlTickets += QString("AND t.id_tienda = %1 ").arg(idTiendaFiltro);
    if (!targetUsuarioId.isEmpty())
      sqlTickets += "AND (t.usuario = :u OR t.usuario = :u2) ";
    if (!fechaI.isEmpty())
      sqlTickets += "AND t.fecha >= :f1 ";
    if (!fechaF.isEmpty())
      sqlTickets += "AND t.fecha <= :f2 ";
    sqlTickets +=
        QString("ORDER BY t.fecha DESC, t.hora DESC LIMIT %1").arg(limite);

    QSqlQuery qT(dbNube);
    qT.prepare(sqlTickets);
    if (!targetUsuarioId.isEmpty()) {
      qT.bindValue(":u", targetUsuarioId);
      qT.bindValue(":u2", usuarioFiltro);
    }
    if (!fechaI.isEmpty())
      qT.bindValue(":f1", fechaI);
    if (!fechaF.isEmpty())
      qT.bindValue(":f2", fechaF);

    if (qT.exec()) {
      consultadoNube = true;
      while (qT.next()) {
        QJsonObject tObj;
        tObj["ticket"] = qT.value("ticket").toString();
        tObj["fecha"] = qT.value("fecha_str").toString();
        tObj["hora"] = qT.value("hora").toString();
        tObj["total"] =
            QString::number(qT.value("total").toDouble(), 'f', 2) + " €";
        tObj["tienda"] = qT.value("nombre_tienda").toString();
        arrayTickets.append(tObj);
      }
    }

    // B. Top productos vendidos
    QString sqlProds = "SELECT l.cod, l.descripcion, SUM(l.cantidad) AS c "
                       "FROM lineasticket_nube l "
                       "JOIN tickets_nube t ON l.id_tienda = t.id_tienda AND "
                       "l.nticket = t.ticket "
                       "WHERE 1=1 ";
    if (idTiendaFiltro > 0)
      sqlProds += QString("AND l.id_tienda = %1 ").arg(idTiendaFiltro);
    if (!targetUsuarioId.isEmpty())
      sqlProds += "AND (t.usuario = :u OR t.usuario = :u2) ";
    if (!fechaI.isEmpty())
      sqlProds += "AND t.fecha >= :f1 ";
    if (!fechaF.isEmpty())
      sqlProds += "AND t.fecha <= :f2 ";
    sqlProds += "GROUP BY l.cod, l.descripcion ORDER BY c DESC LIMIT 15";

    QSqlQuery qP(dbNube);
    qP.prepare(sqlProds);
    if (!targetUsuarioId.isEmpty()) {
      qP.bindValue(":u", targetUsuarioId);
      qP.bindValue(":u2", usuarioFiltro);
    }
    if (!fechaI.isEmpty())
      qP.bindValue(":f1", fechaI);
    if (!fechaF.isEmpty())
      qP.bindValue(":f2", fechaF);

    if (qP.exec()) {
      while (qP.next()) {
        QString cod = qP.value("cod").toString();
        QString desc = qP.value("descripcion").toString();
        double cant = qP.value("c").toDouble();
        mapProductos[cod] = qMakePair(desc, cant);
      }
    }
  }

  if (!consultadoNube) {
    QStringList conexiones = resolverConexiones(tiendaFiltro);
    for (const QString &connName : conexiones) {
      if (!QSqlDatabase::contains(connName) ||
          !QSqlDatabase::database(connName).isOpen())
        continue;
      QSqlDatabase db = QSqlDatabase::database(connName);
      QString nombreTienda =
          (connName == "DB" || (conf && connName == conf->getConexionLocal()))
              ? "Tienda Local"
              : connName;

      // 1. Tickets recientes
      QString sqlTickets =
          QString("SELECT ticket, DATE_FORMAT(fecha, '%Y-%m-%d') AS fecha_str, "
                  "hora, total "
                  "FROM tickets WHERE 1=1 ") +
          (targetUsuarioId.isEmpty() ? ""
                                     : "AND (usuario = :u OR usuario = :u2) ") +
          (fechaI.isEmpty() ? "" : "AND fecha >= :f1 ") +
          (fechaF.isEmpty() ? "" : "AND fecha <= :f2 ") + " UNION ALL " +
          "SELECT ticket, DATE_FORMAT(fecha, '%Y-%m-%d') AS fecha_str, hora, "
          "total " +
          "FROM ticketss WHERE 1=1 " +
          (targetUsuarioId.isEmpty()
               ? ""
               : "AND (usuario = :u_b OR usuario = :u2_b) ") +
          (fechaI.isEmpty() ? "" : "AND fecha >= :f1_b ") +
          (fechaF.isEmpty() ? "" : "AND fecha <= :f2_b ") +
          QString(" ORDER BY fecha_str DESC, hora DESC LIMIT %1").arg(limite);

      QSqlQuery qT(db);
      qT.prepare(sqlTickets);
      if (!targetUsuarioId.isEmpty()) {
        qT.bindValue(":u", targetUsuarioId);
        qT.bindValue(":u2", usuarioFiltro);
        qT.bindValue(":u_b", targetUsuarioId);
        qT.bindValue(":u2_b", usuarioFiltro);
      }
      if (!fechaI.isEmpty()) {
        qT.bindValue(":f1", fechaI);
        qT.bindValue(":f1_b", fechaI);
      }
      if (!fechaF.isEmpty()) {
        qT.bindValue(":f2", fechaF);
        qT.bindValue(":f2_b", fechaF);
      }

      if (qT.exec()) {
        while (qT.next()) {
          QJsonObject tObj;
          tObj["ticket"] = qT.value("ticket").toString();
          tObj["fecha"] = qT.value("fecha_str").toString();
          tObj["hora"] = qT.value("hora").toString();
          tObj["total"] =
              QString::number(qT.value("total").toDouble(), 'f', 2) + " €";
          tObj["tienda"] = nombreTienda;
          arrayTickets.append(tObj);
        }
      }

      // 2. Top productos vendidos por el usuario
      QString sqlProds =
          QString("SELECT l.cod, l.descripcion, SUM(l.cantidad) AS c "
                  "FROM lineasticket l JOIN tickets t ON l.nticket = "
                  "CAST(t.ticket AS CHAR) "
                  "WHERE 1=1 ") +
          (targetUsuarioId.isEmpty()
               ? ""
               : "AND (t.usuario = :u OR t.usuario = :u2) ") +
          (fechaI.isEmpty() ? "" : "AND t.fecha >= :f1 ") +
          (fechaF.isEmpty() ? "" : "AND t.fecha <= :f2 ") +
          " GROUP BY l.cod, l.descripcion " + " UNION ALL " +
          "SELECT l.cod, l.descripcion, SUM(l.cantidad) AS c " +
          "FROM lineasticketss l JOIN ticketss t ON l.nticket = CAST(t.ticket "
          "AS CHAR) " +
          "WHERE 1=1 " +
          (targetUsuarioId.isEmpty()
               ? ""
               : "AND (t.usuario = :u_b OR t.usuario = :u2_b) ") +
          (fechaI.isEmpty() ? "" : "AND t.fecha >= :f1_b ") +
          (fechaF.isEmpty() ? "" : "AND t.fecha <= :f2_b ") +
          " GROUP BY l.cod, l.descripcion";

      QSqlQuery qP(db);
      qP.prepare(sqlProds);
      if (!targetUsuarioId.isEmpty()) {
        qP.bindValue(":u", targetUsuarioId);
        qP.bindValue(":u2", usuarioFiltro);
        qP.bindValue(":u_b", targetUsuarioId);
        qP.bindValue(":u2_b", usuarioFiltro);
      }
      if (!fechaI.isEmpty()) {
        qP.bindValue(":f1", fechaI);
        qP.bindValue(":f1_b", fechaI);
      }
      if (!fechaF.isEmpty()) {
        qP.bindValue(":f2", fechaF);
        qP.bindValue(":f2_b", fechaF);
      }

      if (qP.exec()) {
        while (qP.next()) {
          QString cod = qP.value("cod").toString();
          QString desc = qP.value("descripcion").toString();
          double cant = qP.value("c").toDouble();
          if (!mapProductos.contains(cod)) {
            mapProductos[cod] = qMakePair(desc, cant);
          } else {
            mapProductos[cod].second += cant;
          }
        }
      }
    }
  }

  // Ordenar top productos
  struct ProdItem {
    QString cod;
    QString desc;
    double cantidad;
  };
  QList<ProdItem> listaProds;
  for (auto it = mapProductos.begin(); it != mapProductos.end(); ++it) {
    ProdItem pi;
    pi.cod = it.key();
    pi.desc = it.value().first;
    pi.cantidad = it.value().second;
    listaProds.append(pi);
  }
  std::sort(listaProds.begin(), listaProds.end(),
            [](const ProdItem &a, const ProdItem &b) {
              return a.cantidad > b.cantidad;
            });

  QJsonArray arrayTopProds;
  int topLim = qMin(15, listaProds.size());
  for (int i = 0; i < topLim; ++i) {
    QJsonObject pObj;
    pObj["codigo"] = listaProds[i].cod;
    pObj["descripcion"] = listaProds[i].desc;
    pObj["unidades_vendidas"] = listaProds[i].cantidad;
    arrayTopProds.append(pObj);
  }

  QJsonObject res;
  res["tipo_resultado"] = "actividad_usuario";
  res["usuario"] = mapaNombres.value(targetUsuarioId, usuarioFiltro);
  if (!fechaI.isEmpty())
    res["fecha_inicio"] = fechaI;
  if (!fechaF.isEmpty())
    res["fecha_fin"] = fechaF;
  res["total_tickets_recientes"] = arrayTickets.size();
  res["ultimos_tickets"] = arrayTickets;
  res["top_productos_mas_vendidos"] = arrayTopProds;

  return res;
}

// ─────────────────────────────────────────────────────────────────────────────
// Implementación de Nuevas Herramientas Analíticas y de Gestión en la Nube
// ─────────────────────────────────────────────────────────────────────────────

/**
 * @brief Consulta los movimientos de caja chica y efectivo (entradasalida_nube
 * / entradasalida).
 */
QJsonObject AsistenteIA::toolConsultarMovimientosCaja(const QJsonObject &args) {
  QJsonObject res;

  // Validación de permisos
  if (conf && conf->permisos() &&
      !conf->permisos()->tiene("cajas.entradas_salidas") &&
      !conf->permisos()->tiene("cajas")) {
    res["error"] = "Permiso denegado: El usuario no tiene permiso para "
                   "consultar movimientos de caja chica.";
    return res;
  }

  QString tiendaFiltro = args.value("tienda").toString().trimmed();
  if (tiendaFiltro.isEmpty())
    tiendaFiltro = "todas";

  QString fechaI = args.value("fecha_inicio").toString().trimmed();
  if (fechaI.isEmpty())
    fechaI = args.value("fecha").toString().trimmed();
  QString fechaF = args.value("fecha_fin").toString().trimmed();

  // Normalizar formato "yyyy-MM" si el modelo solo pasa año y mes
  static const QRegularExpression regMes("^(\\d{4})-(\\d{2})$");
  if (regMes.match(fechaI).hasMatch()) {
    QDate dMes = QDate::fromString(fechaI + "-01", "yyyy-MM-dd");
    if (dMes.isValid()) {
      fechaI = dMes.toString("yyyy-MM-dd");
      if (fechaF.isEmpty()) {
        fechaF = QDate(dMes.year(), dMes.month(), dMes.daysInMonth())
                     .toString("yyyy-MM-dd");
      }
    }
  }
  if (regMes.match(fechaF).hasMatch()) {
    QDate dMes = QDate::fromString(fechaF + "-01", "yyyy-MM-dd");
    if (dMes.isValid()) {
      fechaF = QDate(dMes.year(), dMes.month(), dMes.daysInMonth())
                   .toString("yyyy-MM-dd");
    }
  }

  QString tipo = args.value("tipo").toString().trimmed().toLower();
  QString concepto = args.value("concepto").toString().trimmed();
  if (concepto.isEmpty())
    concepto = args.value("descripcion").toString().trimmed();
  if (concepto.isEmpty())
    concepto = args.value("filtro").toString().trimmed();
  QString usuario = args.value("usuario").toString().trimmed();

  int limite = args.value("limite").toInt();
  if (limite <= 0)
    limite = args.value("limit").toInt();
  if (esPeticionDeUnSoloRegistro(obtenerUltimoTextoUsuario(), args)) {
    limite = 1;
  } else if (limite <= 0 || limite > 50) {
    limite = 30;
  }

  int idTiendaFiltro = resolverIdTiendaFiltro(tiendaFiltro);

  QJsonArray arrayMovimientos;
  double totalEntradas = 0.0;
  double totalSalidas = 0.0;
  QMap<QString, double> porTienda;
  QMap<QString, double> porTipo;
  bool consultadoNube = false;

  // 1. Si la nube está disponible, consultar entradasalida_nube
  if (QSqlDatabase::contains(SyncManager::CONEXION_NUBE) &&
      QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen()) {
    QSqlDatabase dbNube = QSqlDatabase::database(SyncManager::CONEXION_NUBE);
    QString sql =
        "SELECT e.id_tienda, COALESCE(t.nombre, CONCAT('Tienda ', "
        "e.id_tienda)) AS nombre_tienda, "
        "e.id_local, DATE_FORMAT(e.fecha, '%Y-%m-%d') AS fecha_fmt, e.hora, "
        "e.cantidad, e.idTiposRentrada, "
        "COALESCE(tr.nombre, 'Sin Clasificar') AS tipo_nombre, "
        "COALESCE(e.descripcion, '') AS concepto, "
        "COALESCE(e.usuario, 'Sin Usuario') AS usuario "
        "FROM entradasalida_nube e "
        "LEFT JOIN tiendas t ON e.id_tienda = t.id "
        "LEFT JOIN tiposRentradas tr ON e.idTiposRentrada = tr.id "
        "WHERE 1=1 ";

    if (idTiendaFiltro > 0)
      sql += QString("AND e.id_tienda = %1 ").arg(idTiendaFiltro);
    if (!fechaI.isEmpty())
      sql += "AND e.fecha >= :f1 ";
    if (!fechaF.isEmpty())
      sql += "AND e.fecha <= :f2 ";
    if (tipo == "entradas" || tipo == "entrada" || tipo == "ingreso")
      sql += "AND e.cantidad > 0 ";
    else if (tipo == "salidas" || tipo == "salida" || tipo == "gasto" ||
             tipo == "retirada")
      sql += "AND e.cantidad < 0 ";
    if (!concepto.isEmpty())
      sql += "AND (LOWER(e.descripcion) LIKE :con OR LOWER(tr.nombre) LIKE "
             ":con2) ";
    if (!usuario.isEmpty())
      sql += "AND LOWER(e.usuario) LIKE :usu ";
    sql +=
        QString("ORDER BY e.fecha DESC, e.hora DESC, e.id_local DESC LIMIT %1")
            .arg(limite);

    QSqlQuery q(dbNube);
    q.prepare(sql);
    if (!fechaI.isEmpty())
      q.bindValue(":f1", fechaI);
    if (!fechaF.isEmpty())
      q.bindValue(":f2", fechaF);
    if (!concepto.isEmpty()) {
      q.bindValue(":con", "%" + concepto.toLower() + "%");
      q.bindValue(":con2", "%" + concepto.toLower() + "%");
    }
    if (!usuario.isEmpty())
      q.bindValue(":usu", "%" + usuario.toLower() + "%");

    if (q.exec()) {
      consultadoNube = true;
      while (q.next()) {
        QJsonObject item;
        QString tNom = q.value("nombre_tienda").toString();
        double cant = q.value("cantidad").toDouble();
        QString tipoNom = q.value("tipo_nombre").toString();

        item["id"] = q.value("id_local").toInt();
        item["tienda"] = tNom;
        item["fecha"] = q.value("fecha_fmt").toString();
        item["hora"] = q.value("hora").toString();
        item["tipo_operacion"] =
            (cant >= 0 ? "Entrada / Ingreso" : "Salida / Gasto");
        item["categoria"] = tipoNom;
        item["concepto"] = q.value("concepto").toString();
        item["importe"] = QString::number(cant, 'f', 2) + " €";
        item["usuario"] = q.value("usuario").toString();

        if (cant >= 0)
          totalEntradas += cant;
        else
          totalSalidas += cant;

        porTienda[tNom] += cant;
        porTipo[tipoNom] += cant;
        arrayMovimientos.append(item);
      }
    }
  }

  if (!consultadoNube) {
    QStringList conexiones = resolverConexiones(tiendaFiltro);
    for (const QString &connName : conexiones) {
      if (!QSqlDatabase::contains(connName) ||
          !QSqlDatabase::database(connName).isOpen())
        continue;
      QSqlDatabase db = QSqlDatabase::database(connName);
      QString nombreTienda =
          (connName == "DB" || (conf && connName == conf->getConexionLocal()))
              ? "Tienda Local"
              : connName;

      QString sql =
          "SELECT e.id, DATE_FORMAT(e.fecha, '%Y-%m-%d') AS fecha_fmt, e.hora, "
          "e.cantidad, e.idTiposRentrada, "
          "COALESCE(tr.nombre, 'Sin Clasificar') AS tipo_nombre, "
          "COALESCE(e.descripcion, '') AS concepto, "
          "COALESCE(e.usuario, 'Sin Usuario') AS usuario "
          "FROM entradasalida e "
          "LEFT JOIN tiposRentradas tr ON e.idTiposRentrada = tr.id "
          "WHERE 1=1 ";

      if (!fechaI.isEmpty())
        sql += "AND e.fecha >= :f1 ";
      if (!fechaF.isEmpty())
        sql += "AND e.fecha <= :f2 ";
      if (tipo == "entradas" || tipo == "entrada" || tipo == "ingreso")
        sql += "AND e.cantidad > 0 ";
      else if (tipo == "salidas" || tipo == "salida" || tipo == "gasto" ||
               tipo == "retirada")
        sql += "AND e.cantidad < 0 ";
      if (!concepto.isEmpty())
        sql += "AND (LOWER(e.descripcion) LIKE :con OR LOWER(tr.nombre) LIKE "
               ":con2) ";
      if (!usuario.isEmpty())
        sql += "AND LOWER(e.usuario) LIKE :usu ";
      sql += QString("ORDER BY e.fecha DESC, e.hora DESC, e.id DESC LIMIT %1")
                 .arg(limite);

      QSqlQuery q(db);
      q.prepare(sql);
      if (!fechaI.isEmpty())
        q.bindValue(":f1", fechaI);
      if (!fechaF.isEmpty())
        q.bindValue(":f2", fechaF);
      if (!concepto.isEmpty()) {
        q.bindValue(":con", "%" + concepto.toLower() + "%");
        q.bindValue(":con2", "%" + concepto.toLower() + "%");
      }
      if (!usuario.isEmpty())
        q.bindValue(":usu", "%" + usuario.toLower() + "%");

      if (q.exec()) {
        while (q.next()) {
          QJsonObject item;
          double cant = q.value("cantidad").toDouble();
          QString tipoNom = q.value("tipo_nombre").toString();

          item["id"] = q.value("id").toInt();
          item["tienda"] = nombreTienda;
          item["fecha"] = q.value("fecha_fmt").toString();
          item["hora"] = q.value("hora").toString();
          item["tipo_operacion"] =
              (cant >= 0 ? "Entrada / Ingreso" : "Salida / Gasto");
          item["categoria"] = tipoNom;
          item["concepto"] = q.value("concepto").toString();
          item["importe"] = QString::number(cant, 'f', 2) + " €";
          item["usuario"] = q.value("usuario").toString();

          if (cant >= 0)
            totalEntradas += cant;
          else
            totalSalidas += cant;

          porTienda[nombreTienda] += cant;
          porTipo[tipoNom] += cant;
          arrayMovimientos.append(item);
        }
      }
    }
  }

  QJsonObject objTiendas;
  for (auto it = porTienda.begin(); it != porTienda.end(); ++it) {
    objTiendas[it.key()] = QString::number(it.value(), 'f', 2) + " €";
  }

  QJsonObject objTipos;
  for (auto it = porTipo.begin(); it != porTipo.end(); ++it) {
    objTipos[it.key()] = QString::number(it.value(), 'f', 2) + " €";
  }

  res["tipo_resultado"] = "movimientos_caja_efectivo";
  res["total_movimientos"] = arrayMovimientos.size();
  res["total_entradas"] = QString::number(totalEntradas, 'f', 2) + " €";
  res["total_salidas"] = QString::number(totalSalidas, 'f', 2) + " €";
  res["saldo_neto"] =
      QString::number(totalEntradas + totalSalidas, 'f', 2) + " €";
  res["resumen_por_tienda"] = objTiendas;
  res["resumen_por_categoria"] = objTipos;
  res["movimientos"] = arrayMovimientos;
  return res;
}

/**
 * @brief Compara el stock entre todas las tiendas y detecta desbalances para
 * rebalanceo de inventario.
 */
QJsonObject AsistenteIA::toolComparativaStockTiendas(const QJsonObject &args) {
  QJsonObject res;
  QString prod = args.value("producto").toString().trimmed();
  if (prod.isEmpty())
    prod = args.value("articulo").toString().trimmed();
  if (prod.isEmpty())
    prod = args.value("termino").toString().trimmed();
  if (prod.isEmpty())
    prod = args.value("codigo").toString().trimmed();

  QString fab = args.value("fabricante").toString().trimmed();
  if (fab.isEmpty())
    fab = args.value("marca").toString().trimmed();
  QString fam = args.value("familia").toString().trimmed();
  bool soloDesbal = args.value("solo_desbalanceados").toBool(false);
  int limite = args.value("limite").toInt(25);
  if (limite <= 0)
    limite = 25;

  QSqlDatabase db;
  bool esNube = false;
  if (QSqlDatabase::contains(SyncManager::CONEXION_NUBE) &&
      QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen()) {
    db = QSqlDatabase::database(SyncManager::CONEXION_NUBE);
    esNube = true;
  } else {
    db = obtenerBaseDatos();
  }

  if (!db.isOpen()) {
    res["error"] = "No hay base de datos disponible para comparar stock.";
    return res;
  }

  QJsonArray arrayComparativa;
  int totalDesbalanceados = 0;

  if (esNube) {
    // Obtener lista de artículos coincidentes
    QString sqlArt = "SELECT a.cod, a.descripcion, a.pvp, a.min as stock_min, "
                     "a.max as stock_max, "
                     "COALESCE(b.nombre, 'Sin Marca') AS fabricante, "
                     "COALESCE(f.descripcion, 'Sin Familia') AS familia "
                     "FROM articulos a "
                     "LEFT JOIN fabricantes b ON a.fabricante = b.id "
                     "LEFT JOIN familias f ON a.familia = f.id "
                     "WHERE 1=1 ";
    if (!prod.isEmpty())
      sqlArt += "AND (a.descripcion LIKE :p1 OR a.cod = :p2) ";
    if (!fab.isEmpty())
      sqlArt += "AND b.nombre LIKE :fb ";
    if (!fam.isEmpty())
      sqlArt += "AND f.descripcion LIKE :fm ";
    sqlArt += QString("LIMIT %1").arg(limite * 2);

    QSqlQuery qArt(db);
    qArt.prepare(sqlArt);
    if (!prod.isEmpty()) {
      qArt.bindValue(":p1", "%" + prod + "%");
      qArt.bindValue(":p2", prod);
    }
    if (!fab.isEmpty())
      qArt.bindValue(":fb", "%" + fab + "%");
    if (!fam.isEmpty())
      qArt.bindValue(":fm", "%" + fam + "%");

    if (qArt.exec()) {
      while (qArt.next()) {
        QString cod = qArt.value("cod").toString();
        QString desc = qArt.value("descripcion").toString();
        double pvp = qArt.value("pvp").toDouble();
        double sMin = qArt.value("stock_min").toDouble();
        QString fabNom = qArt.value("fabricante").toString();

        // Consultar stock por tienda física
        QSqlQuery qStk(db);
        qStk.prepare("SELECT t.id, COALESCE(t.nombre, CONCAT('Tienda ', t.id)) "
                     "AS tienda_nom, "
                     "COALESCE(SUM(s.cantidad), 0) AS stock_tienda "
                     "FROM tiendas t "
                     "LEFT JOIN stock_tiendas_nube s ON t.id = s.id_tienda AND "
                     "s.cod = :cod "
                     "GROUP BY t.id, t.nombre ORDER BY t.id ASC");
        qStk.bindValue(":cod", cod);

        QJsonObject objTiendasStock;
        double totalCadena = 0.0;
        int tiendasConStock = 0;
        int tiendasSinStock = 0;
        QString tiendaMayorStock;
        double maxStockTienda = 0.0;
        QStringList tiendasAgotadas;

        if (qStk.exec()) {
          while (qStk.next()) {
            QString tNom = qStk.value("tienda_nom").toString();
            double stk = qStk.value("stock_tienda").toDouble();
            objTiendasStock[tNom] = stk;
            totalCadena += stk;
            if (stk > 0) {
              tiendasConStock++;
              if (stk > maxStockTienda) {
                maxStockTienda = stk;
                tiendaMayorStock = tNom;
              }
            } else {
              tiendasSinStock++;
              tiendasAgotadas.append(tNom);
            }
          }
        }

        bool desbalanceado =
            (tiendasConStock > 0 && tiendasSinStock > 0 && maxStockTienda >= 2);
        if (desbalanceado)
          totalDesbalanceados++;

        if (soloDesbal && !desbalanceado)
          continue;

        QJsonObject item;
        item["codigo"] = cod;
        item["producto"] = desc;
        item["fabricante"] = fabNom;
        item["pvp"] = QString::number(pvp, 'f', 2) + " €";
        item["stock_minimo"] = sMin;
        item["stock_total_cadena"] = totalCadena;
        item["stock_por_tienda"] = objTiendasStock;

        if (desbalanceado) {
          item["estado_inventario"] =
              QString("⚠️ DESBALANCEADO: Disponible en %1 (%2 uds), pero "
                      "AGOTADO en %3.")
                  .arg(tiendaMayorStock,
                       QString::number(maxStockTienda, 'f', 0),
                       tiendasAgotadas.join(", "));
          item["sugerencia_rebalanceo"] =
              QString("Traspasar %1 unidades desde '%2' hacia '%3'")
                  .arg(QString::number(qMax(1.0, maxStockTienda / 2.0), 'f', 0),
                       tiendaMayorStock, tiendasAgotadas.first());
        } else if (totalCadena == 0) {
          item["estado_inventario"] =
              "❌ Agotado en todas las tiendas (Requiere pedido a proveedor).";
        } else {
          item["estado_inventario"] = "✅ Inventario equilibrado.";
        }

        arrayComparativa.append(item);
        if (arrayComparativa.size() >= limite)
          break;
      }
    }
  } else {
    // Fallback local
    QSqlQuery q(db);
    QString sql =
        "SELECT a.cod, a.descripcion, a.pvp, a.min, COALESCE(s.stock, 0) as "
        "stock_local "
        "FROM articulos a LEFT JOIN stock s ON a.cod = s.cod WHERE 1=1 ";
    if (!prod.isEmpty())
      sql += "AND (a.descripcion LIKE :p1 OR a.cod = :p2) ";
    sql += QString("LIMIT %1").arg(limite);
    q.prepare(sql);
    if (!prod.isEmpty()) {
      q.bindValue(":p1", "%" + prod + "%");
      q.bindValue(":p2", prod);
    }
    if (q.exec()) {
      while (q.next()) {
        QJsonObject item;
        item["codigo"] = q.value("cod").toString();
        item["producto"] = q.value("descripcion").toString();
        item["pvp"] = QString::number(q.value("pvp").toDouble(), 'f', 2) + " €";
        item["stock_local"] = q.value("stock_local").toDouble();
        arrayComparativa.append(item);
      }
    }
  }

  res["tipo_resultado"] = "comparativa_stock_intertiendas";
  res["total_articulos_analizados"] = arrayComparativa.size();
  res["total_articulos_desbalanceados"] = totalDesbalanceados;
  res["articulos"] = arrayComparativa;
  return res;
}

/**
 * @brief Audita los arqueos y cierres diarios de caja para detectar
 * discrepancias y descuadres (arqueos_nube / arqueos).
 */
QJsonObject AsistenteIA::toolAuditoriaDescuadresCaja(const QJsonObject &args) {
  QJsonObject res;

  // Validación de permisos
  if (conf && conf->permisos() &&
      !conf->permisos()->tiene("cajas.ver_arqueos") &&
      !conf->permisos()->tiene("cajas")) {
    res["error"] = "Permiso denegado: El usuario no tiene permiso para auditar "
                   "arqueos de caja.";
    return res;
  }

  QString tiendaFiltro = args.value("tienda").toString().trimmed();
  if (tiendaFiltro.isEmpty())
    tiendaFiltro = "todas";

  QString fechaI = args.value("fecha_inicio").toString().trimmed();
  if (fechaI.isEmpty())
    fechaI = args.value("fecha").toString().trimmed();
  QString fechaF = args.value("fecha_fin").toString().trimmed();

  // Normalizar formato "yyyy-MM" si el modelo solo pasa año y mes
  static const QRegularExpression regMes("^(\\d{4})-(\\d{2})$");
  if (regMes.match(fechaI).hasMatch()) {
    QDate dMes = QDate::fromString(fechaI + "-01", "yyyy-MM-dd");
    if (dMes.isValid()) {
      fechaI = dMes.toString("yyyy-MM-dd");
      if (fechaF.isEmpty()) {
        fechaF = QDate(dMes.year(), dMes.month(), dMes.daysInMonth())
                     .toString("yyyy-MM-dd");
      }
    }
  }
  if (regMes.match(fechaF).hasMatch()) {
    QDate dMes = QDate::fromString(fechaF + "-01", "yyyy-MM-dd");
    if (dMes.isValid()) {
      fechaF = QDate(dMes.year(), dMes.month(), dMes.daysInMonth())
                   .toString("yyyy-MM-dd");
    }
  }

  bool soloConDescuadre = args.contains("solo_con_descuadre")
                              ? args.value("solo_con_descuadre").toBool(true)
                              : true;
  QString usuario = args.value("usuario").toString().trimmed();
  int limite = args.value("limite").toInt(25);
  if (limite <= 0)
    limite = 25;

  int idTiendaFiltro = resolverIdTiendaFiltro(tiendaFiltro);

  QJsonArray arrayArqueos;
  double descuadreNetoAcumulado = 0.0;
  double totalFaltantes = 0.0;
  double totalSobrantes = 0.0;
  int conteoConDescuadre = 0;
  QMap<QString, double> descuadresPorTienda;
  QMap<QString, double> descuadresPorUsuario;
  bool consultadoNube = false;

  if (QSqlDatabase::contains(SyncManager::CONEXION_NUBE) &&
      QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen()) {
    QSqlDatabase dbNube = QSqlDatabase::database(SyncManager::CONEXION_NUBE);
    QString sql =
        "SELECT a.id_tienda, COALESCE(t.nombre, CONCAT('Tienda ', "
        "a.id_tienda)) AS nombre_tienda, "
        "a.id_local, DATE_FORMAT(a.fecha, '%Y-%m-%d') AS fecha_fmt, a.hora, "
        "a.ventasEfectivo, a.ventasTarjeta, a.entradas, a.efectivoReal, "
        "a.efectivoContado, "
        "a.descuadre, COALESCE(a.usuario, 'Sin Usuario') AS usuario "
        "FROM arqueos_nube a "
        "LEFT JOIN tiendas t ON a.id_tienda = t.id "
        "WHERE 1=1 ";

    if (idTiendaFiltro > 0)
      sql += QString("AND a.id_tienda = %1 ").arg(idTiendaFiltro);
    if (!fechaI.isEmpty())
      sql += "AND a.fecha >= :f1 ";
    if (!fechaF.isEmpty())
      sql += "AND a.fecha <= :f2 ";
    if (soloConDescuadre)
      sql += "AND (a.descuadre < -0.01 OR a.descuadre > 0.01) ";
    if (!usuario.isEmpty())
      sql += "AND LOWER(a.usuario) LIKE :usu ";
    sql += QString("ORDER BY a.fecha DESC, a.hora DESC LIMIT %1").arg(limite);

    QSqlQuery q(dbNube);
    q.prepare(sql);
    if (!fechaI.isEmpty())
      q.bindValue(":f1", fechaI);
    if (!fechaF.isEmpty())
      q.bindValue(":f2", fechaF);
    if (!usuario.isEmpty())
      q.bindValue(":usu", "%" + usuario.toLower() + "%");

    if (q.exec()) {
      consultadoNube = true;
      while (q.next()) {
        QJsonObject arq;
        QString tNom = q.value("nombre_tienda").toString();
        QString uNom = q.value("usuario").toString();
        double desc = q.value("descuadre").toDouble();

        arq["id"] = q.value("id_local").toInt();
        arq["tienda"] = tNom;
        arq["fecha"] = q.value("fecha_fmt").toString();
        arq["hora"] = q.value("hora").toString();
        arq["usuario"] = uNom;
        arq["ventas_efectivo"] =
            QString::number(q.value("ventasEfectivo").toDouble(), 'f', 2) +
            " €";
        arq["ventas_tarjeta"] =
            QString::number(q.value("ventasTarjeta").toDouble(), 'f', 2) + " €";
        arq["entradas_caja"] =
            QString::number(q.value("entradas").toDouble(), 'f', 2) + " €";
        arq["efectivo_teorico_real"] =
            QString::number(q.value("efectivoReal").toDouble(), 'f', 2) + " €";
        arq["efectivo_contado"] =
            QString::number(q.value("efectivoContado").toDouble(), 'f', 2) +
            " €";
        arq["descuadre"] = QString::number(desc, 'f', 2) + " €";

        if (qAbs(desc) >= 0.01) {
          conteoConDescuadre++;
          descuadreNetoAcumulado += desc;
          if (desc < 0) {
            totalFaltantes += qAbs(desc);
            arq["tipo_descuadre"] =
                QString("❌ FALTANTE DE CAJA (%1 €)")
                    .arg(QString::number(qAbs(desc), 'f', 2));
          } else {
            totalSobrantes += desc;
            arq["tipo_descuadre"] = QString("⚠️ SOBRANTE DE CAJA (+%1 €)")
                                        .arg(QString::number(desc, 'f', 2));
          }
          descuadresPorTienda[tNom] += desc;
          descuadresPorUsuario[uNom] += desc;
        } else {
          arq["tipo_descuadre"] = "✅ Arqueo exacto (Sin descuadre)";
        }

        arrayArqueos.append(arq);
      }
    }
  }

  if (!consultadoNube) {
    QStringList conexiones = resolverConexiones(tiendaFiltro);
    for (const QString &connName : conexiones) {
      if (!QSqlDatabase::contains(connName) ||
          !QSqlDatabase::database(connName).isOpen())
        continue;
      QSqlDatabase db = QSqlDatabase::database(connName);
      QString nombreTienda =
          (connName == "DB" || (conf && connName == conf->getConexionLocal()))
              ? "Tienda Local"
              : connName;

      QString sql =
          "SELECT a.id, DATE_FORMAT(a.fecha, '%Y-%m-%d') AS fecha_fmt, a.hora, "
          "a.ventasEfectivo, a.ventasTarjeta, a.entradas, a.efectivoReal, "
          "a.efectivoContado, "
          "a.descuadre, COALESCE(a.usuario, 'Sin Usuario') AS usuario "
          "FROM arqueos a WHERE 1=1 ";

      if (!fechaI.isEmpty())
        sql += "AND a.fecha >= :f1 ";
      if (!fechaF.isEmpty())
        sql += "AND a.fecha <= :f2 ";
      if (soloConDescuadre)
        sql += "AND (a.descuadre < -0.01 OR a.descuadre > 0.01) ";
      if (!usuario.isEmpty())
        sql += "AND LOWER(a.usuario) LIKE :usu ";
      sql += QString("ORDER BY a.fecha DESC, a.hora DESC LIMIT %1").arg(limite);

      QSqlQuery q(db);
      q.prepare(sql);
      if (!fechaI.isEmpty())
        q.bindValue(":f1", fechaI);
      if (!fechaF.isEmpty())
        q.bindValue(":f2", fechaF);
      if (!usuario.isEmpty())
        q.bindValue(":usu", "%" + usuario.toLower() + "%");

      if (q.exec()) {
        while (q.next()) {
          QJsonObject arq;
          QString uNom = q.value("usuario").toString();
          double desc = q.value("descuadre").toDouble();

          arq["id"] = q.value("id").toInt();
          arq["tienda"] = nombreTienda;
          arq["fecha"] = q.value("fecha_fmt").toString();
          arq["hora"] = q.value("hora").toString();
          arq["usuario"] = uNom;
          arq["descuadre"] = QString::number(desc, 'f', 2) + " €";

          if (qAbs(desc) >= 0.01) {
            conteoConDescuadre++;
            descuadreNetoAcumulado += desc;
            if (desc < 0)
              totalFaltantes += qAbs(desc);
            else
              totalSobrantes += desc;
            descuadresPorTienda[nombreTienda] += desc;
            descuadresPorUsuario[uNom] += desc;
          }

          arrayArqueos.append(arq);
        }
      }
    }
  }

  QJsonObject objTiendasDesc;
  for (auto it = descuadresPorTienda.begin(); it != descuadresPorTienda.end();
       ++it) {
    objTiendasDesc[it.key()] = QString::number(it.value(), 'f', 2) + " €";
  }

  QJsonObject objUsuariosDesc;
  for (auto it = descuadresPorUsuario.begin(); it != descuadresPorUsuario.end();
       ++it) {
    objUsuariosDesc[it.key()] = QString::number(it.value(), 'f', 2) + " €";
  }

  res["tipo_resultado"] = "auditoria_descuadres_arqueos";
  res["total_arqueos_revisados"] = arrayArqueos.size();
  res["total_arqueos_con_descuadre"] = conteoConDescuadre;
  res["total_faltantes_efectivo"] =
      QString::number(totalFaltantes, 'f', 2) + " €";
  res["total_sobrantes_efectivo"] =
      QString::number(totalSobrantes, 'f', 2) + " €";
  res["descuadre_neto_global"] =
      QString::number(descuadreNetoAcumulado, 'f', 2) + " €";
  res["descuadre_por_tienda"] = objTiendasDesc;
  res["descuadre_por_cajero"] = objUsuariosDesc;
  res["arqueos"] = arrayArqueos;
  return res;
}

/**
 * @brief Genera estadísticas agregadas y resumen de compras a proveedores
 * externos (pedidos_nube / pedidos).
 */
QJsonObject
AsistenteIA::toolResumenComprasProveedores(const QJsonObject &args) {
  QJsonObject res;

  // Validación de permisos de compras a proveedores o estadísticas
  if (conf && conf->permisos() && !conf->permisos()->tiene("proveedores") &&
      !conf->permisos()->tiene("estadisticas")) {
    res["error"] = "Permiso denegado: El usuario activo no tiene autorización "
                   "para consultar estadísticas o compras a proveedores.";
    return res;
  }

  QString provFiltro = args.value("proveedor").toString().trimmed();
  QString fechaI = args.value("fecha_inicio").toString().trimmed();
  if (fechaI.isEmpty())
    fechaI = args.value("fecha").toString().trimmed();
  QString fechaF = args.value("fecha_fin").toString().trimmed();

  // Normalizar formato "yyyy-MM" si el modelo solo pasa año y mes
  static const QRegularExpression regMes("^(\\d{4})-(\\d{2})$");
  if (regMes.match(fechaI).hasMatch()) {
    QDate dMes = QDate::fromString(fechaI + "-01", "yyyy-MM-dd");
    if (dMes.isValid()) {
      fechaI = dMes.toString("yyyy-MM-dd");
      if (fechaF.isEmpty()) {
        fechaF = QDate(dMes.year(), dMes.month(), dMes.daysInMonth())
                     .toString("yyyy-MM-dd");
      }
    }
  }
  if (regMes.match(fechaF).hasMatch()) {
    QDate dMes = QDate::fromString(fechaF + "-01", "yyyy-MM-dd");
    if (dMes.isValid()) {
      fechaF = QDate(dMes.year(), dMes.month(), dMes.daysInMonth())
                   .toString("yyyy-MM-dd");
    }
  }

  QString tiendaFiltro = args.value("tienda").toString().trimmed();
  if (tiendaFiltro.isEmpty())
    tiendaFiltro = "todas";

  int idTiendaFiltro = resolverIdTiendaFiltro(tiendaFiltro);

  int limite = args.value("limite").toInt(20);
  if (limite <= 0)
    limite = 20;

  QSqlDatabase db;
  bool esNube = false;
  if (QSqlDatabase::contains(SyncManager::CONEXION_NUBE) &&
      QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen()) {
    db = QSqlDatabase::database(SyncManager::CONEXION_NUBE);
    esNube = true;
  } else {
    db = obtenerBaseDatos();
  }

  if (!db.isOpen()) {
    res["error"] = "Base de datos no disponible para resumen de compras.";
    return res;
  }

  QJsonArray arrayProveedores;
  double totalGastadoGlobal = 0.0;
  int totalPedidosGlobal = 0;

  if (esNube) {
    QString sql = "SELECT p.idProveedor, COALESCE(pr.nombre, 'Sin Proveedor') "
                  "AS proveedor_nom, "
                  "COUNT(p.id_local) AS num_pedidos, "
                  "SUM(p.nArticulos) AS total_unidades, "
                  "SUM(p.totalbase) AS base_total, "
                  "SUM(p.total) AS total_gastado, "
                  "AVG(p.total) AS ticket_medio "
                  "FROM pedidos_nube p "
                  "LEFT JOIN proveedores pr ON p.idProveedor = pr.idProveedor "
                  "WHERE 1=1 ";

    if (idTiendaFiltro > 0)
      sql += QString("AND p.id_tienda = %1 ").arg(idTiendaFiltro);
    if (!provFiltro.isEmpty())
      sql += "AND (LOWER(pr.nombre) LIKE :prov OR p.idProveedor = :idProv) ";
    if (!fechaI.isEmpty())
      sql += "AND p.fechaPedido >= :f1 ";
    if (!fechaF.isEmpty())
      sql += "AND p.fechaPedido <= :f2 ";
    sql += QString("GROUP BY p.idProveedor, pr.nombre ORDER BY total_gastado "
                   "DESC LIMIT %1")
               .arg(limite);

    QSqlQuery q(db);
    q.prepare(sql);
    if (!provFiltro.isEmpty()) {
      q.bindValue(":prov", "%" + provFiltro.toLower() + "%");
      q.bindValue(":idProv", provFiltro.toInt());
    }
    if (!fechaI.isEmpty())
      q.bindValue(":f1", fechaI);
    if (!fechaF.isEmpty())
      q.bindValue(":f2", fechaF);

    if (q.exec()) {
      int pos = 1;
      while (q.next()) {
        QJsonObject item;
        int idProv = q.value("idProveedor").toInt();
        QString pNom = q.value("proveedor_nom").toString();
        int nPed = q.value("num_pedidos").toInt();
        int nArt = q.value("total_unidades").toInt();
        double tBase = q.value("base_total").toDouble();
        double tGasto = q.value("total_gastado").toDouble();
        double tMedio = q.value("ticket_medio").toDouble();

        item["posicion"] = pos++;
        item["id_proveedor"] = idProv;
        item["proveedor"] = pNom;
        item["pedidos_realizados"] = nPed;
        item["unidades_compradas"] = nArt;
        item["base_imponible_total"] = QString::number(tBase, 'f', 2) + " €";
        item["total_gastado_proveedor"] =
            QString::number(tGasto, 'f', 2) + " €";
        item["pedido_medio"] = QString::number(tMedio, 'f', 2) + " €";

        totalGastadoGlobal += tGasto;
        totalPedidosGlobal += nPed;
        arrayProveedores.append(item);
      }
    }
  } else {
    // Fallback local
    QString sql = "SELECT p.idProveedor, COALESCE(pr.nombre, 'Sin Proveedor') "
                  "AS proveedor_nom, "
                  "COUNT(p.id) AS num_pedidos, "
                  "SUM(p.nArticulos) AS total_unidades, "
                  "SUM(p.totalbase) AS base_total, "
                  "SUM(p.total) AS total_gastado, "
                  "AVG(p.total) AS ticket_medio "
                  "FROM pedidos p "
                  "LEFT JOIN proveedores pr ON p.idProveedor = pr.idProveedor "
                  "WHERE 1=1 ";
    if (!provFiltro.isEmpty())
      sql += "AND (LOWER(pr.nombre) LIKE :prov OR p.idProveedor = :idProv) ";
    if (!fechaI.isEmpty())
      sql += "AND p.fechaPedido >= :f1 ";
    if (!fechaF.isEmpty())
      sql += "AND p.fechaPedido <= :f2 ";
    sql += QString("GROUP BY p.idProveedor, pr.nombre ORDER BY total_gastado "
                   "DESC LIMIT %1")
               .arg(limite);

    QSqlQuery q(db);
    q.prepare(sql);
    if (!provFiltro.isEmpty()) {
      q.bindValue(":prov", "%" + provFiltro.toLower() + "%");
      q.bindValue(":idProv", provFiltro.toInt());
    }
    if (!fechaI.isEmpty())
      q.bindValue(":f1", fechaI);
    if (!fechaF.isEmpty())
      q.bindValue(":f2", fechaF);

    if (q.exec()) {
      int pos = 1;
      while (q.next()) {
        QJsonObject item;
        item["posicion"] = pos++;
        item["id_proveedor"] = q.value("idProveedor").toInt();
        item["proveedor"] = q.value("proveedor_nom").toString();
        item["pedidos_realizados"] = q.value("num_pedidos").toInt();
        item["unidades_compradas"] = q.value("total_unidades").toInt();
        item["base_imponible_total"] =
            QString::number(q.value("base_total").toDouble(), 'f', 2) + " €";
        item["total_gastado_proveedor"] =
            QString::number(q.value("total_gastado").toDouble(), 'f', 2) + " €";
        item["pedido_medio"] =
            QString::number(q.value("ticket_medio").toDouble(), 'f', 2) + " €";

        totalGastadoGlobal += q.value("total_gastado").toDouble();
        totalPedidosGlobal += q.value("num_pedidos").toInt();
        arrayProveedores.append(item);
      }
    }
  }

  res["tipo_resultado"] = "resumen_compras_proveedores";
  if (!provFiltro.isEmpty())
    res["proveedor_filtrado"] = provFiltro;
  if (!fechaI.isEmpty())
    res["fecha_inicio"] = fechaI;
  if (!fechaF.isEmpty())
    res["fecha_fin"] = fechaF;
  res["total_proveedores_encontrados"] = arrayProveedores.size();
  res["total_pedidos_analizados"] = totalPedidosGlobal;
  res["gasto_total_compras"] =
      QString::number(totalGastadoGlobal, 'f', 2) + " €";
  res["ranking_proveedores"] = arrayProveedores;
  return res;
}

/**
 * @brief Consulta el histórico consolidado de traspasos entre tiendas físicas
 * (salidas_nube / salidaGenero).
 */
QJsonObject
AsistenteIA::toolConsultarTraspasosIntertiendas(const QJsonObject &args) {
  QJsonObject res;

  // Validación defensiva de permisos para movimientos de stock o salidas
  if (conf && conf->permisos() && !conf->permisos()->tiene("movimientos") &&
      !conf->permisos()->tiene("salidas")) {
    res["error"] = "Permiso denegado: El usuario activo no tiene autorización "
                   "para consultar traspasos o movimientos entre tiendas.";
    return res;
  }

  QString origenFiltro = args.value("tienda_origen").toString().trimmed();
  if (origenFiltro.isEmpty())
    origenFiltro = args.value("origen").toString().trimmed();
  if (origenFiltro.isEmpty())
    origenFiltro = "todas";

  QString destinoFiltro = args.value("tienda_destino").toString().trimmed();
  if (destinoFiltro.isEmpty())
    destinoFiltro = args.value("destino").toString().trimmed();
  if (destinoFiltro.isEmpty())
    destinoFiltro = "todas";

  QString prod = args.value("producto").toString().trimmed();
  if (prod.isEmpty())
    prod = args.value("articulo").toString().trimmed();
  if (prod.isEmpty())
    prod = args.value("cod").toString().trimmed();

  QString fechaI = args.value("fecha_inicio").toString().trimmed();
  if (fechaI.isEmpty())
    fechaI = args.value("fecha").toString().trimmed();
  QString fechaF = args.value("fecha_fin").toString().trimmed();

  // Normalizar formato "yyyy-MM" si el modelo solo pasa año y mes
  static const QRegularExpression regMes("^(\\d{4})-(\\d{2})$");
  if (regMes.match(fechaI).hasMatch()) {
    QDate dMes = QDate::fromString(fechaI + "-01", "yyyy-MM-dd");
    if (dMes.isValid()) {
      fechaI = dMes.toString("yyyy-MM-dd");
      if (fechaF.isEmpty()) {
        fechaF = QDate(dMes.year(), dMes.month(), dMes.daysInMonth())
                     .toString("yyyy-MM-dd");
      }
    }
  }
  if (regMes.match(fechaF).hasMatch()) {
    QDate dMes = QDate::fromString(fechaF + "-01", "yyyy-MM-dd");
    if (dMes.isValid()) {
      fechaF = QDate(dMes.year(), dMes.month(), dMes.daysInMonth())
                   .toString("yyyy-MM-dd");
    }
  }

  int limite = args.value("limite").toInt();
  if (limite <= 0)
    limite = args.value("limit").toInt();
  if (esPeticionDeUnSoloRegistro(obtenerUltimoTextoUsuario(), args)) {
    limite = 1;
  } else if (limite <= 0 || limite > 50) {
    limite = 30;
  }

  QSqlDatabase db;
  bool esNube = false;
  if (QSqlDatabase::contains(SyncManager::CONEXION_NUBE) &&
      QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen()) {
    db = QSqlDatabase::database(SyncManager::CONEXION_NUBE);
    esNube = true;
  } else {
    db = obtenerBaseDatos();
  }

  if (!db.isOpen()) {
    res["error"] = "Base de datos no disponible para consultar traspasos.";
    return res;
  }

  QJsonArray arrayTraspasos;
  double totalUnidades = 0.0;
  double totalValorPvp = 0.0;
  QMap<QString, double> flujoRutas; // "Origen -> Destino" -> Unidades

  if (esNube) {
    QString sql =
        "SELECT s.id_local, s.id_tienda_origen, COALESCE(t_orig.nombre, "
        "CONCAT('Tienda ', s.id_tienda_origen)) AS origen_nom, "
        "s.idTienda_destino, COALESCE(t_dest.nombre, CONCAT('Tienda ', "
        "s.idTienda_destino)) AS destino_nom, "
        "s.cod, DATE_FORMAT(s.fechaEntrada, '%Y-%m-%d') AS fecha_envio, "
        "s.descripcion, s.cantidad, "
        "COALESCE(DATE_FORMAT(s.fechaCaducidad, '%Y-%m-%d'), '') AS fecha_cad, "
        "s.pvp "
        "FROM salidas_nube s "
        "LEFT JOIN tiendas t_orig ON s.id_tienda_origen = t_orig.id "
        "LEFT JOIN tiendas t_dest ON s.idTienda_destino = t_dest.id "
        "WHERE 1=1 ";

    if (!origenFiltro.isEmpty() &&
        !origenFiltro.contains("toda", Qt::CaseInsensitive) &&
        origenFiltro != "local") {
      sql += "AND (LOWER(t_orig.nombre) LIKE :orig OR s.id_tienda_origen = "
             ":idOrig) ";
    }
    if (!destinoFiltro.isEmpty() &&
        !destinoFiltro.contains("toda", Qt::CaseInsensitive)) {
      sql += "AND (LOWER(t_dest.nombre) LIKE :dest OR s.idTienda_destino = "
             ":idDest) ";
    }
    if (!prod.isEmpty()) {
      sql += "AND (s.descripcion LIKE :prod OR s.cod LIKE :prod2) ";
    }
    if (!fechaI.isEmpty()) {
      sql += "AND s.fechaEntrada >= :f1 ";
    }
    if (!fechaF.isEmpty()) {
      sql += "AND s.fechaEntrada <= :f2 ";
    }
    sql += QString("ORDER BY s.fechaEntrada DESC, s.id_local DESC LIMIT %1")
               .arg(limite);

    QSqlQuery q(db);
    q.prepare(sql);
    if (!origenFiltro.isEmpty() &&
        !origenFiltro.contains("toda", Qt::CaseInsensitive) &&
        origenFiltro != "local") {
      q.bindValue(":orig", "%" + origenFiltro.toLower() + "%");
      q.bindValue(":idOrig", origenFiltro.toInt());
    }
    if (!destinoFiltro.isEmpty() &&
        !destinoFiltro.contains("toda", Qt::CaseInsensitive)) {
      q.bindValue(":dest", "%" + destinoFiltro.toLower() + "%");
      q.bindValue(":idDest", destinoFiltro.toInt());
    }
    if (!prod.isEmpty()) {
      q.bindValue(":prod", "%" + prod + "%");
      q.bindValue(":prod2", "%" + prod + "%");
    }
    if (!fechaI.isEmpty())
      q.bindValue(":f1", fechaI);
    if (!fechaF.isEmpty())
      q.bindValue(":f2", fechaF);

    if (q.exec()) {
      while (q.next()) {
        QJsonObject item;
        QString orig = q.value("origen_nom").toString();
        QString dest = q.value("destino_nom").toString();
        double cant = q.value("cantidad").toDouble();
        double pvp = q.value("pvp").toDouble();

        item["id"] = q.value("id_local").toInt();
        item["tienda_origen"] = orig;
        item["tienda_destino"] = dest;
        item["codigo"] = q.value("cod").toString();
        item["producto"] = q.value("descripcion").toString();
        item["cantidad_enviada"] = cant;
        item["fecha_envio"] = q.value("fecha_envio").toString();
        QString fCad = q.value("fecha_cad").toString();
        if (!fCad.isEmpty() && fCad != "2000-01-01")
          item["caducidad"] = fCad;
        item["pvp_unitario"] = QString::number(pvp, 'f', 2) + " €";
        item["valor_total_pvp"] = QString::number(pvp * cant, 'f', 2) + " €";

        totalUnidades += cant;
        totalValorPvp += (pvp * cant);
        flujoRutas[QString("%1 ➔ %2").arg(orig, dest)] += cant;
        arrayTraspasos.append(item);
      }
    }
  } else {
    // Fallback local
    QSqlQuery q(db);
    QString sql =
        "SELECT s.id, s.cod, DATE_FORMAT(s.fechaEntrada, '%Y-%m-%d') AS "
        "fecha_envio, "
        "s.descripcion, s.cantidad, s.pvp, s.idTienda, COALESCE(t.nombre, "
        "CONCAT('Tienda ', s.idTienda)) AS destino_nom "
        "FROM salidaGenero s LEFT JOIN tiendas t ON s.idTienda = t.id WHERE "
        "1=1 ";
    if (!prod.isEmpty())
      sql += "AND (s.descripcion LIKE :prod OR s.cod LIKE :prod2) ";
    sql += QString("ORDER BY s.fechaEntrada DESC LIMIT %1").arg(limite);
    q.prepare(sql);
    if (!prod.isEmpty()) {
      q.bindValue(":prod", "%" + prod + "%");
      q.bindValue(":prod2", "%" + prod + "%");
    }
    if (q.exec()) {
      while (q.next()) {
        QJsonObject item;
        double cant = q.value("cantidad").toDouble();
        double pvp = q.value("pvp").toDouble();
        item["id"] = q.value("id").toInt();
        item["tienda_origen"] = "Tienda Local";
        item["tienda_destino"] = q.value("destino_nom").toString();
        item["codigo"] = q.value("cod").toString();
        item["producto"] = q.value("descripcion").toString();
        item["cantidad_enviada"] = cant;
        item["fecha_envio"] = q.value("fecha_envio").toString();
        item["pvp_unitario"] = QString::number(pvp, 'f', 2) + " €";
        totalUnidades += cant;
        totalValorPvp += (pvp * cant);
        arrayTraspasos.append(item);
      }
    }
  }

  QJsonObject objRutas;
  for (auto it = flujoRutas.begin(); it != flujoRutas.end(); ++it) {
    objRutas[it.key()] = QString("%1 unidades").arg(it.value());
  }

  res["tipo_resultado"] = "traspasos_intertiendas_mercancia";
  res["filtro_tienda_origen"] = origenFiltro;
  res["filtro_tienda_destino"] = destinoFiltro;
  if (!prod.isEmpty())
    res["filtro_producto"] = prod;
  res["total_traspasos_encontrados"] = arrayTraspasos.size();
  res["total_unidades_transferidas"] = totalUnidades;
  res["valor_total_mercancia_pvp"] =
      QString::number(totalValorPvp, 'f', 2) + " €";
  res["flujo_por_rutas"] = objRutas;
  res["traspasos"] = arrayTraspasos;
  return res;
}

/**
 * @brief Busca facturas y albaranes de compra a proveedores para un producto o
 * artículo específico.
 *
 * Permite buscar por código de barras (EAN), descripción del producto,
 * proveedor o número de documento a lo largo de las distintas tiendas
 * configuradas. Si el usuario filtra por un proveedor específico y no hay
 * coincidencias pero el artículo sí fue comprado a otros proveedores, detecta y
 * reporta automáticamente los proveedores reales con sus correspondientes
 * facturas y fechas de compra.
 *
 * Cumple estrictamente con el formato de fechas "yyyy-MM-dd" y el estilo global
 * del proyecto.
 *
 * @param args Objeto JSON con los filtros de búsqueda
 * @return QJsonObject con las líneas de compra, albaranes, facturas y resumen
 */
QJsonObject
AsistenteIA::toolBuscarFacturasCompraArticulo(const QJsonObject &args) {
  QJsonObject res;

  QString codigo = args.value("codigo").toString().trimmed();
  if (codigo.isEmpty())
    codigo = args.value("cod").toString().trimmed();
  if (codigo.isEmpty())
    codigo = args.value("ean").toString().trimmed();

  QString producto = args.value("producto").toString().trimmed();
  if (producto.isEmpty())
    producto = args.value("termino").toString().trimmed();
  if (producto.isEmpty())
    producto = args.value("descripcion").toString().trimmed();

  QString proveedor = args.value("proveedor").toString().trimmed();

  QString numDoc = args.value("numero_documento").toString().trimmed();
  if (numDoc.isEmpty())
    numDoc = args.value("factura").toString().trimmed();
  if (numDoc.isEmpty())
    numDoc = args.value("albaran").toString().trimmed();
  if (numDoc.isEmpty())
    numDoc = args.value("documento").toString().trimmed();
  if (numDoc.isEmpty())
    numDoc = args.value("ndocumento").toString().trimmed();

  QString tiendaFiltro = args.value("tienda").toString().trimmed();
  if (tiendaFiltro.isEmpty())
    tiendaFiltro = "todas";

  QString fechaI = args.value("fecha_inicio").toString().trimmed();
  if (fechaI.isEmpty())
    fechaI = args.value("fecha").toString().trimmed();
  QString fechaF = args.value("fecha_fin").toString().trimmed();

  // Normalizar formato "yyyy-MM" si el modelo solo pasa año y mes
  static const QRegularExpression regMes("^(\\d{4})-(\\d{2})$");
  if (regMes.match(fechaI).hasMatch()) {
    QDate dMes = QDate::fromString(fechaI + "-01", "yyyy-MM-dd");
    if (dMes.isValid()) {
      fechaI = dMes.toString("yyyy-MM-dd");
      if (fechaF.isEmpty()) {
        fechaF = QDate(dMes.year(), dMes.month(), dMes.daysInMonth())
                     .toString("yyyy-MM-dd");
      }
    }
  }
  if (regMes.match(fechaF).hasMatch()) {
    QDate dMes = QDate::fromString(fechaF + "-01", "yyyy-MM-dd");
    if (dMes.isValid()) {
      fechaF = QDate(dMes.year(), dMes.month(), dMes.daysInMonth())
                   .toString("yyyy-MM-dd");
    }
  }

  QString userText = obtenerUltimoTextoUsuario();

  // Corrección defensiva: limpiar valores genéricos o confundidos en 'producto'
  if (!producto.isEmpty()) {
    const QString prodLow = producto.toLower();
    if (prodLow == "todos" || prodLow == "todo" || prodLow == "all" ||
        prodLow == "*" || prodLow == "compras" || prodLow == "facturas" ||
        prodLow == "albaranes" || prodLow == "articulos" ||
        prodLow == "artículos" || prodLow == "productos") {
      producto.clear();
    } else if (!proveedor.isEmpty() &&
               prodLow.compare(proveedor.toLower()) == 0) {
      producto.clear();
    } else if (!detectarNombreTiendaEnTexto(producto).isEmpty()) {
      if (tiendaFiltro.isEmpty() || tiendaFiltro == "todas") {
        tiendaFiltro = producto;
      }
      producto.clear();
    }
  }

  // Corrección defensiva: si la IA confundió el nombre de una tienda con el proveedor
  if (!proveedor.isEmpty()) {
    if (!detectarNombreTiendaEnTexto(proveedor).isEmpty()) {
      if (tiendaFiltro.isEmpty() || tiendaFiltro == "todas") {
        tiendaFiltro = proveedor;
      }
      proveedor.clear();
    }
  }

  // Si no se busca un artículo ni un documento concreto, delegar a toolConsultarPedidos
  // para devolver el listado completo de cabeceras de facturas/pedidos agrupados por documento y tienda.
  if (codigo.isEmpty() && producto.isEmpty() && numDoc.isEmpty() &&
      (!proveedor.isEmpty() || tiendaFiltro != "todas")) {
    QJsonObject argsPed = args;
    argsPed["proveedor"] = proveedor;
    argsPed["tienda"] = tiendaFiltro;
    if (!fechaI.isEmpty())
      argsPed["fecha_inicio"] = fechaI;
    if (!fechaF.isEmpty())
      argsPed["fecha_fin"] = fechaF;
    if (!argsPed.contains("incluir_lineas"))
      argsPed["incluir_lineas"] = false;
    return toolConsultarPedidos(argsPed);
  }

  int limite = args.value("limite").toInt();
  if (limite <= 0)
    limite = args.value("limit").toInt();
  if (esPeticionDeUnSoloRegistro(userText, args)) {
    limite = 1;
  } else if (limite <= 0 || limite > 50) {
    limite = 20;
  }

  if (codigo.isEmpty() && producto.isEmpty() && numDoc.isEmpty() &&
      proveedor.isEmpty()) {
    res["error"] = "Debe proporcionar al menos un código, descripción de "
                   "producto, proveedor o número de documento.";
    return res;
  }

  // Pre-resolución de códigos auxiliares y productos similares
  QStringList codigosRelacionados;
  if (!codigo.isEmpty()) {
    codigosRelacionados.append(codigo);
    // Buscar si hay códigos auxiliares asociados
    QSqlDatabase dbLocal = obtenerBaseDatos();
    if (dbLocal.isOpen()) {
      QSqlQuery qAux(dbLocal);
      qAux.prepare("SELECT aux FROM codaux WHERE cod = :c UNION SELECT cod "
                   "FROM codaux WHERE aux = :c2");
      qAux.bindValue(":c", codigo);
      qAux.bindValue(":c2", codigo);
      if (qAux.exec()) {
        while (qAux.next()) {
          QString a = qAux.value(0).toString().trimmed();
          if (!a.isEmpty() && !codigosRelacionados.contains(a))
            codigosRelacionados.append(a);
        }
      }
    }
  } else if (!producto.isEmpty()) {
    QSqlDatabase dbLocal = obtenerBaseDatos();
    if (dbLocal.isOpen()) {
      QSqlQuery qProd(dbLocal);
      qProd.prepare(
          "SELECT cod FROM articulos WHERE descripcion LIKE :desc LIMIT 10");
      qProd.bindValue(":desc", "%" + producto + "%");
      if (qProd.exec()) {
        while (qProd.next()) {
          QString c = qProd.value(0).toString().trimmed();
          if (!c.isEmpty() && !codigosRelacionados.contains(c))
            codigosRelacionados.append(c);
        }
      }
    }
  }

  QStringList conexiones = resolverConexiones(tiendaFiltro);
  QJsonArray arrayLineas;
  QStringList proveedoresAlternativos;
  bool huboAvisoProveedor = false;

  // Función auxiliar para buscar facturas en la base de datos centralizada de
  // la Nube (nubeCervantes)
  auto ejecutarBusquedaNube =
      [&](const QString &filtroProveedor) -> QJsonArray {
    QJsonArray lineasEncontradas;
    QSqlDatabase dbNube = obtenerBaseDatosNube();
    if (!dbNube.isOpen())
      return lineasEncontradas;

    // Resolver el filtro de tienda para la consulta consolidada en la Nube
    int idTiendaFiltro = resolverIdTiendaFiltro(tiendaFiltro);

    QString provClean = filtroProveedor.toLower().trimmed();
    provClean.replace("-", " ").replace("_", " ").replace(".", " ");
    QStringList tokensProv =
        provClean.split(QRegularExpression("\\s+"), Qt::SkipEmptyParts);

    QString sql =
        "SELECT lp.id_local AS id_linea, lp.id_tienda, lp.nDocumento, "
        "lp.idProveedor, "
        "COALESCE(pr.nombre, 'Proveedor Desconocido') AS nombre_proveedor, "
        "lp.cod, lp.descripcion, lp.cantidad, lp.bonificacion, lp.costo, "
        "lp.descuento1, "
        "lp.base, lp.tipoIva, lp.totalbase, lp.iva, lp.re, lp.pvp, "
        "COALESCE(DATE_FORMAT(p.fechaPedido, '%Y-%m-%d'), '') AS fecha_doc, "
        "COALESCE(DATE_FORMAT(lp.fc, '%Y-%m-%d'), '') AS fecha_cad, "
        "'Pedido / Factura Compra' AS tipo_documento, "
        "COALESCE(t.nombre, CONCAT('Tienda ', lp.id_tienda)) AS nombre_tienda, "
        "COALESCE(p.nFactura, '') AS factura_asociada "
        "FROM lineaspedido_nube lp "
        "LEFT JOIN proveedores pr ON lp.idProveedor = pr.idProveedor "
        "LEFT JOIN pedidos_nube p ON (lp.nDocumento = p.npedido OR "
        "lp.nDocumento = p.nFactura) "
        "     AND lp.idProveedor = p.idProveedor AND lp.id_tienda = "
        "p.id_tienda "
        "LEFT JOIN tiendas t ON lp.id_tienda = t.id "
        "WHERE 1=1 ";

    if (idTiendaFiltro > 0) {
      sql += QString("AND lp.id_tienda = %1 ").arg(idTiendaFiltro);
    }

    if (!codigosRelacionados.isEmpty()) {
      QStringList escaped;
      for (const QString &c : codigosRelacionados)
        escaped.append("'" + c + "'");
      sql += QString("AND (lp.cod IN (%1) ").arg(escaped.join(","));
      if (!producto.isEmpty())
        sql += "OR LOWER(lp.descripcion) LIKE :prodDesc) ";
      else
        sql += ") ";
    } else if (!producto.isEmpty()) {
      sql += "AND LOWER(lp.descripcion) LIKE :prodDesc ";
    }

    if (!filtroProveedor.isEmpty()) {
      sql += "AND (LOWER(REPLACE(REPLACE(pr.nombre, '-', ' '), '_', ' ')) LIKE "
             ":provClean "
             "     OR LOWER(pr.nombre) LIKE :provRaw ";
      if (tokensProv.size() > 1) {
        sql += " OR (";
        for (int ti = 0; ti < tokensProv.size(); ++ti) {
          if (ti > 0)
            sql += " AND ";
          sql += QString("LOWER(pr.nombre) LIKE :provTok%1").arg(ti);
        }
        sql += ") ";
      }
      if (filtroProveedor.toInt() > 0) {
        sql += " OR lp.idProveedor = :idProv ";
      }
      sql += ") ";
    }

    if (!numDoc.isEmpty()) {
      sql += "AND (lp.nDocumento LIKE :numDoc OR p.nFactura LIKE :numDoc2) ";
    }

    if (!fechaI.isEmpty()) {
      sql += "AND p.fechaPedido >= :f1 ";
    }
    if (!fechaF.isEmpty()) {
      sql += "AND p.fechaPedido <= :f2 ";
    }

    sql += QString("ORDER BY COALESCE(p.fechaPedido, '1970-01-01') DESC, "
                   "lp.id_local DESC LIMIT %1")
               .arg(limite);

    QSqlQuery q(dbNube);
    q.prepare(sql);
    if (!producto.isEmpty()) {
      q.bindValue(":prodDesc", "%" + producto.toLower() + "%");
    }
    if (!filtroProveedor.isEmpty()) {
      q.bindValue(":provClean", "%" + provClean + "%");
      q.bindValue(":provRaw", "%" + filtroProveedor.toLower() + "%");
      for (int ti = 0; ti < tokensProv.size(); ++ti) {
        q.bindValue(QString(":provTok%1").arg(ti), "%" + tokensProv[ti] + "%");
      }
      if (filtroProveedor.toInt() > 0) {
        q.bindValue(":idProv", filtroProveedor.toInt());
      }
    }
    if (!numDoc.isEmpty()) {
      q.bindValue(":numDoc", "%" + numDoc + "%");
      q.bindValue(":numDoc2", "%" + numDoc + "%");
    }
    if (!fechaI.isEmpty())
      q.bindValue(":f1", fechaI);
    if (!fechaF.isEmpty())
      q.bindValue(":f2", fechaF);

    if (q.exec()) {
      while (q.next()) {
        QJsonObject item;
        item["id_linea"] = q.value("id_linea").toInt();
        item["tienda"] = q.value("nombre_tienda").toString();
        item["numero_documento"] = q.value("nDocumento").toString();
        item["tipo_documento"] = q.value("tipo_documento").toString();
        QString fDoc = q.value("fecha_doc").toString();
        item["fecha_documento"] = fDoc.isEmpty() ? "Sin fecha" : fDoc;
        item["id_proveedor"] = q.value("idProveedor").toInt();
        item["proveedor"] = q.value("nombre_proveedor").toString();
        item["codigo"] = q.value("cod").toString();
        item["descripcion"] = q.value("descripcion").toString();
        item["cantidad"] = q.value("cantidad").toInt();
        item["bonificacion"] = q.value("bonificacion").toInt();
        if (conf && conf->permisos() &&
            conf->permisos()->tiene("articulos.coste")) {
          item["costo"] =
              QString::number(q.value("costo").toDouble(), 'f', 2) + " €";
          item["descuento"] =
              QString::number(q.value("descuento1").toDouble(), 'f', 2) + " %";
          item["base_unitaria"] =
              QString::number(q.value("base").toDouble(), 'f', 4) + " €";
          item["total_base"] =
              QString::number(q.value("totalbase").toDouble(), 'f', 2) + " €";
        }
        item["iva"] =
            QString::number(q.value("tipoIva").toDouble(), 'f', 1) + " %";
        item["pvp"] = QString::number(q.value("pvp").toDouble(), 'f', 2) + " €";

        QString fCad = q.value("fecha_cad").toString();
        if (!fCad.isEmpty() && fCad != "2000-01-01" && fCad != "1970-01-01") {
          item["fecha_caducidad"] = fCad;
        }
        QString fAsoc = q.value("factura_asociada").toString();
        if (!fAsoc.isEmpty())
          item["factura_asociada"] = fAsoc;

        lineasEncontradas.append(item);
        if (lineasEncontradas.size() >= limite)
          break;
      }
    } else {
      qDebug() << "toolBuscarFacturasCompraArticulo error en Nube:"
               << q.lastError().text();
    }
    return lineasEncontradas;
  };

  // Función auxiliar para buscar facturas en bases de datos locales o VPN
  auto ejecutarBusquedaFacturas =
      [&](const QString &filtroProveedor) -> QJsonArray {
    QJsonArray lineasEncontradas;
    QString provClean = filtroProveedor.toLower().trimmed();
    provClean.replace("-", " ").replace("_", " ").replace(".", " ");
    QStringList tokensProv =
        provClean.split(QRegularExpression("\\s+"), Qt::SkipEmptyParts);

    for (const QString &connName : conexiones) {
      if (!QSqlDatabase::contains(connName) ||
          !QSqlDatabase::database(connName).isOpen()) {
        continue;
      }

      QSqlDatabase db = QSqlDatabase::database(connName);
      QString nombreTienda =
          (connName == "DB" || (conf && connName == conf->getConexionLocal()))
              ? "Tienda Local"
              : connName;

      QString sql =
          "SELECT lp.id AS id_linea, lp.nDocumento, lp.idProveedor, "
          "COALESCE(pr.nombre, 'Proveedor Desconocido') AS nombre_proveedor, "
          "lp.cod, lp.descripcion, lp.cantidad, lp.bonificacion, lp.costo, "
          "lp.descuento1, "
          "lp.base, lp.tipoIva, lp.totalbase, lp.iva, lp.re, lp.pvp, "
          "COALESCE(DATE_FORMAT(f.fechaFactura, '%Y-%m-%d'), "
          "DATE_FORMAT(a.fechaFactura, '%Y-%m-%d'), DATE_FORMAT(p.fechaPedido, "
          "'%Y-%m-%d'), '') AS fecha_doc, "
          "COALESCE(DATE_FORMAT(lp.fc, '%Y-%m-%d'), '') AS fecha_cad, "
          "CASE "
          "  WHEN f.id IS NOT NULL THEN 'Factura' "
          "  WHEN a.id IS NOT NULL THEN 'Albarán' "
          "  WHEN p.id IS NOT NULL THEN 'Pedido' "
          "  ELSE 'Documento de Compra' "
          "END AS tipo_documento, "
          "COALESCE(f.pagada, 0) AS pagada, "
          "COALESCE(a.facturada, 0) AS facturada, "
          "COALESCE(a.idFactura, '') AS factura_asociada "
          "FROM lineaspedido lp "
          "LEFT JOIN proveedores pr ON lp.idProveedor = pr.idProveedor "
          "LEFT JOIN facturas f ON lp.nDocumento = f.nFactura AND "
          "lp.idProveedor = f.idProveedor "
          "LEFT JOIN albaranes a ON lp.nDocumento = a.nFactura AND "
          "lp.idProveedor = a.idProveedor "
          "LEFT JOIN pedidos p ON (lp.nDocumento = p.npedido OR lp.nDocumento "
          "= p.nFactura) AND lp.idProveedor = p.idProveedor "
          "WHERE 1=1 ";

      if (!codigosRelacionados.isEmpty()) {
        QStringList escaped;
        for (const QString &c : codigosRelacionados)
          escaped.append("'" + c + "'");
        sql += QString("AND (lp.cod IN (%1) ").arg(escaped.join(","));
        if (!producto.isEmpty()) {
          sql += "OR LOWER(lp.descripcion) LIKE :prodDesc) ";
        } else {
          sql += ") ";
        }
      } else if (!producto.isEmpty()) {
        sql += "AND LOWER(lp.descripcion) LIKE :prodDesc ";
      }

      if (!filtroProveedor.isEmpty()) {
        sql += "AND (LOWER(REPLACE(REPLACE(pr.nombre, '-', ' '), '_', ' ')) "
               "LIKE :provClean "
               "     OR LOWER(pr.nombre) LIKE :provRaw ";
        if (tokensProv.size() > 1) {
          sql += " OR (";
          for (int ti = 0; ti < tokensProv.size(); ++ti) {
            if (ti > 0)
              sql += " AND ";
            sql += QString("LOWER(pr.nombre) LIKE :provTok%1").arg(ti);
          }
          sql += ") ";
        }
        if (filtroProveedor.toInt() > 0) {
          sql += " OR lp.idProveedor = :idProv ";
        }
        sql += ") ";
      }

      if (!numDoc.isEmpty()) {
        sql += "AND (lp.nDocumento LIKE :numDoc OR a.idFactura LIKE :numDoc2) ";
      }

      if (!fechaI.isEmpty()) {
        sql += "AND (f.fechaFactura >= :f1 OR a.fechaFactura >= :f1 OR "
               "p.fechaPedido >= :f1) ";
      }

      if (!fechaF.isEmpty()) {
        sql += "AND (f.fechaFactura <= :f2 OR a.fechaFactura <= :f2 OR "
               "p.fechaPedido <= :f2) ";
      }

      sql += QString("ORDER BY COALESCE(f.fechaFactura, a.fechaFactura, "
                     "p.fechaPedido, '1970-01-01') DESC, lp.id DESC LIMIT %1")
                 .arg(limite);

      QSqlQuery q(db);
      q.prepare(sql);

      if (!producto.isEmpty()) {
        q.bindValue(":prodDesc", "%" + producto.toLower() + "%");
      }
      if (!filtroProveedor.isEmpty()) {
        q.bindValue(":provClean", "%" + provClean + "%");
        q.bindValue(":provRaw", "%" + filtroProveedor.toLower() + "%");
        for (int ti = 0; ti < tokensProv.size(); ++ti) {
          q.bindValue(QString(":provTok%1").arg(ti),
                      "%" + tokensProv[ti] + "%");
        }
        if (filtroProveedor.toInt() > 0) {
          q.bindValue(":idProv", filtroProveedor.toInt());
        }
      }
      if (!numDoc.isEmpty()) {
        q.bindValue(":numDoc", "%" + numDoc + "%");
        q.bindValue(":numDoc2", "%" + numDoc + "%");
      }
      if (!fechaI.isEmpty())
        q.bindValue(":f1", fechaI);
      if (!fechaF.isEmpty())
        q.bindValue(":f2", fechaF);

      if (q.exec()) {
        while (q.next()) {
          QJsonObject item;
          item["id_linea"] = q.value("id_linea").toInt();
          item["tienda"] = nombreTienda;
          item["numero_documento"] = q.value("nDocumento").toString();
          item["tipo_documento"] = q.value("tipo_documento").toString();
          QString fDoc = q.value("fecha_doc").toString();
          item["fecha_documento"] = fDoc.isEmpty() ? "Sin fecha" : fDoc;
          item["id_proveedor"] = q.value("idProveedor").toInt();
          item["proveedor"] = q.value("nombre_proveedor").toString();
          item["codigo"] = q.value("cod").toString();
          item["descripcion"] = q.value("descripcion").toString();
          item["cantidad"] = q.value("cantidad").toInt();
          item["bonificacion"] = q.value("bonificacion").toInt();
          if (conf && conf->permisos() &&
              conf->permisos()->tiene("articulos.coste")) {
            item["costo"] =
                QString::number(q.value("costo").toDouble(), 'f', 2) + " €";
            item["descuento"] =
                QString::number(q.value("descuento1").toDouble(), 'f', 2) +
                " %";
            item["base_unitaria"] =
                QString::number(q.value("base").toDouble(), 'f', 4) + " €";
            item["total_base"] =
                QString::number(q.value("totalbase").toDouble(), 'f', 2) + " €";
          }
          item["iva"] =
              QString::number(q.value("tipoIva").toDouble(), 'f', 1) + " %";
          item["pvp"] =
              QString::number(q.value("pvp").toDouble(), 'f', 2) + " €";

          QString fCad = q.value("fecha_cad").toString();
          if (!fCad.isEmpty() && fCad != "2000-01-01" && fCad != "1970-01-01") {
            item["fecha_caducidad"] = fCad;
          }

          QString fAsoc = q.value("factura_asociada").toString();
          if (!fAsoc.isEmpty())
            item["factura_asociada"] = fAsoc;

          lineasEncontradas.append(item);
          if (lineasEncontradas.size() >= limite)
            break;
        }
      } else {
        qDebug() << "toolBuscarFacturasCompraArticulo error en" << connName
                 << ":" << q.lastError().text();
      }

      if (lineasEncontradas.size() >= limite)
        break;
    }
    return lineasEncontradas;
  };

  // 1. Priorizar consulta directa a la base consolidada de la Nube si está
  // disponible
  arrayLineas = ejecutarBusquedaNube(proveedor);

  // 2. Si no se encontraron líneas en la Nube (o la Nube no estaba conectada),
  // consultar en local / VPN
  if (arrayLineas.isEmpty()) {
    arrayLineas = ejecutarBusquedaFacturas(proveedor);
  }

  // 3. Si no se encontraron líneas y el usuario había especificado un
  // proveedor, comprobar si el producto fue comprado a otros proveedores para
  // evitar respuestas vacías falsas
  if (arrayLineas.isEmpty() && !proveedor.isEmpty()) {
    // A) Buscar proveedores alternativos en la base consolidada de la Nube
    QSqlDatabase dbNube = obtenerBaseDatosNube();
    if (dbNube.isOpen()) {
      QString sqlOtros =
          "SELECT DISTINCT COALESCE(pr.nombre, CONCAT('Proveedor ', "
          "lp.idProveedor)) AS prov_nom "
          "FROM lineaspedido_nube lp "
          "LEFT JOIN proveedores pr ON lp.idProveedor = pr.idProveedor "
          "WHERE 1=1 ";
      if (!codigosRelacionados.isEmpty()) {
        QStringList escaped;
        for (const QString &c : codigosRelacionados)
          escaped.append("'" + c + "'");
        sqlOtros += QString("AND lp.cod IN (%1) ").arg(escaped.join(","));
      } else if (!producto.isEmpty()) {
        sqlOtros += "AND LOWER(lp.descripcion) LIKE :desc ";
      }
      sqlOtros += "LIMIT 5";
      QSqlQuery qOtros(dbNube);
      qOtros.prepare(sqlOtros);
      if (!producto.isEmpty() && codigosRelacionados.isEmpty()) {
        qOtros.bindValue(":desc", "%" + producto.toLower() + "%");
      }
      if (qOtros.exec()) {
        while (qOtros.next()) {
          QString pNom = qOtros.value(0).toString().trimmed();
          if (!pNom.isEmpty() && !proveedoresAlternativos.contains(pNom)) {
            proveedoresAlternativos.append(pNom);
          }
        }
      }
    }

    // B) Si aún no hay proveedores alternativos, buscar en conexiones locales
    if (proveedoresAlternativos.isEmpty()) {
      for (const QString &connName : conexiones) {
        if (!QSqlDatabase::contains(connName) ||
            !QSqlDatabase::database(connName).isOpen())
          continue;
        QSqlDatabase db = QSqlDatabase::database(connName);

        QString sqlOtros =
            "SELECT DISTINCT COALESCE(pr.nombre, CONCAT('Proveedor ', "
            "lp.idProveedor)) AS prov_nom "
            "FROM lineaspedido lp "
            "LEFT JOIN proveedores pr ON lp.idProveedor = pr.idProveedor "
            "WHERE 1=1 ";
        if (!codigosRelacionados.isEmpty()) {
          QStringList escaped;
          for (const QString &c : codigosRelacionados)
            escaped.append("'" + c + "'");
          sqlOtros += QString("AND lp.cod IN (%1) ").arg(escaped.join(","));
        } else if (!producto.isEmpty()) {
          sqlOtros += "AND LOWER(lp.descripcion) LIKE :desc ";
        }
        sqlOtros += "LIMIT 5";

        QSqlQuery qOtros(db);
        qOtros.prepare(sqlOtros);
        if (!producto.isEmpty() && codigosRelacionados.isEmpty()) {
          qOtros.bindValue(":desc", "%" + producto.toLower() + "%");
        }
        if (qOtros.exec()) {
          while (qOtros.next()) {
            QString pNom = qOtros.value(0).toString().trimmed();
            if (!pNom.isEmpty() && !proveedoresAlternativos.contains(pNom)) {
              proveedoresAlternativos.append(pNom);
            }
          }
        }
      }
    }

    // Si se encontraron compras con otros proveedores, registrar el aviso
    // conciso
    if (!proveedoresAlternativos.isEmpty()) {
      huboAvisoProveedor = true;
      int limGuardado = limite;
      limite = 1;
      QJsonArray ultimaGeneral = ejecutarBusquedaNube("");
      if (ultimaGeneral.isEmpty())
        ultimaGeneral = ejecutarBusquedaFacturas("");
      limite = limGuardado;
      if (!ultimaGeneral.isEmpty()) {
        QJsonObject ug = ultimaGeneral.first().toObject();
        QJsonObject refUltima;
        refUltima["fecha"] = ug.value("fecha_documento").toString();
        refUltima["proveedor_habitual"] = ug.value("proveedor").toString();
        refUltima["numero_documento"] = ug.value("numero_documento").toString();
        res["referencia_ultima_compra_general"] = refUltima;
      }
    }
  }

  res["tipo_resultado"] = "facturas_compra_articulo";
  if (!codigo.isEmpty())
    res["filtro_codigo"] = codigo;
  if (!producto.isEmpty())
    res["filtro_producto"] = producto;
  if (!proveedor.isEmpty())
    res["filtro_proveedor_solicitado"] = proveedor;
  res["tienda_consultada"] = tiendaFiltro;
  res["total_lineas_encontradas"] = arrayLineas.size();

  if (huboAvisoProveedor) {
    res["requiere_aclaracion"] = true;
    res["tipo_aclaracion"] = "proveedor";
    res["aviso_proveedor"] =
        QString("No se encontraron facturas o compras registradas con el "
                "proveedor '%1' para este producto. "
                "Sin embargo, el producto tiene compras registradas con los "
                "siguientes proveedores: %2.")
            .arg(proveedor, proveedoresAlternativos.join(", "));
    res["proveedores_alternativos_encontrados"] =
        QJsonArray::fromStringList(proveedoresAlternativos);
    res["pregunta_desambiguacion"] =
        QString(
            "¿Deseas que te muestre el detalle de las compras realizadas a %1?")
            .arg(proveedoresAlternativos.join(" o "));
  }

  if (!arrayLineas.isEmpty()) {
    QJsonObject ultimaCompra = arrayLineas.first().toObject();
    QJsonObject resumenUltima;
    resumenUltima["fecha"] = ultimaCompra.value("fecha_documento").toString();
    resumenUltima["documento"] =
        ultimaCompra.value("numero_documento").toString();
    resumenUltima["tipo"] = ultimaCompra.value("tipo_documento").toString();
    resumenUltima["proveedor"] = ultimaCompra.value("proveedor").toString();
    resumenUltima["precio_costo"] = ultimaCompra.value("costo").toString();
    resumenUltima["pvp"] = ultimaCompra.value("pvp").toString();
    resumenUltima["tienda"] = ultimaCompra.value("tienda").toString();
    res["ultima_compra_registrada"] = resumenUltima;
  } else {
    res["mensaje"] = "No se encontraron facturas ni albaranes de compra con "
                     "los criterios especificados.";
  }

  res["lineas_factura"] = arrayLineas;
  return res;
}

/**
 * @brief Consulta los vales de descuento y saldos pendientes de canjear de los
 * clientes.
 *
 * Permite listar los vales activos (estado = 1 por defecto) o canjeados (estado
 * = 2) tanto en la base de datos local como en la nube, informando del cliente
 * asociado, teléfono, importe, fecha de emisión y total acumulado.
 *
 * Cumple con el formato de fechas "yyyy-MM-dd" y el estilo global del proyecto.
 *
 * @param args Filtros de búsqueda (cliente, estado, tienda, limite)
 * @return QJsonObject con el listado de vales, clientes y totales
 */
QJsonObject AsistenteIA::toolConsultarValesClientes(const QJsonObject &args) {
  QJsonObject res;

  // Validación de permisos de acceso a datos de clientes (GDPR / LOPD)
  if (conf && conf->permisos() && !conf->permisos()->tiene("clientes")) {
    res["error"] = "Permiso denegado: El usuario activo no tiene autorización "
                   "para acceder a los datos de vales y saldos de clientes.";
    return res;
  }

  QString clienteFiltro = args.value("cliente").toString().trimmed();
  if (clienteFiltro.isEmpty())
    clienteFiltro = args.value("termino").toString().trimmed();
  if (clienteFiltro.isEmpty())
    clienteFiltro = args.value("nombre").toString().trimmed();

  QString estadoFiltro = args.value("estado").toString().trimmed().toLower();
  // Por defecto 'pendientes' (estado = 1)
  int estadoVal = 1;
  if (estadoFiltro.contains("usad") || estadoFiltro.contains("canje")) {
    estadoVal = 2;
  } else if (estadoFiltro.contains("caduc")) {
    estadoVal = 0;
  } else if (estadoFiltro.contains("toda") || estadoFiltro.contains("todo")) {
    estadoVal = -1; // Todos los estados
  }

  QString tiendaFiltro = args.value("tienda").toString().trimmed();
  int idTiendaFiltro = resolverIdTiendaFiltro(tiendaFiltro);

  int limite = args.value("limite").toInt(30);
  if (limite <= 0 || limite > 100)
    limite = 30;

  QSqlDatabase db;
  if (QSqlDatabase::contains(SyncManager::CONEXION_NUBE) &&
      QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen()) {
    db = QSqlDatabase::database(SyncManager::CONEXION_NUBE);
  } else {
    db = obtenerBaseDatos();
  }

  if (!db.isOpen()) {
    res["error"] = "Base de datos no disponible para consultar vales.";
    return res;
  }

  QString sql =
      "SELECT v.idvales, v.idCliente, COALESCE(c.nombre, '') AS nombre, "
      "COALESCE(c.apellidos, '') AS apellidos, COALESCE(c.telefono, '') AS "
      "telefono, "
      "v.cantidad, DATE_FORMAT(v.fechaEmision, '%Y-%m-%d') AS fecha_emision, "
      "DATE_FORMAT(v.fechaUso, '%Y-%m-%d') AS fecha_uso, v.estado, "
      "v.id_tienda_origen, "
      "COALESCE(t.nombre, CONCAT('Tienda ', v.id_tienda_origen)) AS "
      "nombre_tienda "
      "FROM vales v "
      "LEFT JOIN clientes c ON v.idCliente = c.idCliente "
      "LEFT JOIN tiendas t ON v.id_tienda_origen = t.id "
      "WHERE 1=1 ";

  if (estadoVal >= 0) {
    sql += QString("AND v.estado = %1 ").arg(estadoVal);
  }
  if (idTiendaFiltro > 0) {
    sql += QString("AND v.id_tienda_origen = %1 ").arg(idTiendaFiltro);
  }
  if (!clienteFiltro.isEmpty()) {
    sql += "AND (c.nombre LIKE :cli OR c.apellidos LIKE :cli OR c.telefono "
           "LIKE :cli OR v.idCliente = :cliId) ";
  }

  sql += QString("ORDER BY v.fechaEmision DESC, v.idvales DESC LIMIT %1")
             .arg(limite);

  QSqlQuery q(db);
  q.prepare(sql);
  if (!clienteFiltro.isEmpty()) {
    q.bindValue(":cli", "%" + clienteFiltro + "%");
    q.bindValue(":cliId", clienteFiltro.toInt());
  }

  QJsonArray valesArray;
  double importeTotal = 0.0;

  if (q.exec()) {
    while (q.next()) {
      QJsonObject item;
      int idV = q.value("idvales").toInt();
      int idC = q.value("idCliente").toInt();
      QString nom =
          (q.value("nombre").toString() + " " + q.value("apellidos").toString())
              .trimmed();
      if (nom.isEmpty())
        nom = QString("Cliente #%1").arg(idC);
      double cant = q.value("cantidad").toDouble();
      int st = q.value("estado").toInt();

      QString estadoStr = "Pendiente / Activo";
      if (st == 2)
        estadoStr = "Usado / Canjeado";
      else if (st == 0)
        estadoStr = "Caducado";

      item["id_vale"] = idV;
      item["id_cliente"] = idC;
      item["cliente"] = nom;
      QString tel = q.value("telefono").toString().trimmed();
      if (!tel.isEmpty())
        item["telefono"] = tel;
      item["importe"] = QString::number(cant, 'f', 2) + " €";
      item["fecha_emision"] = q.value("fecha_emision").toString();
      QString fUso = q.value("fecha_uso").toString();
      if (!fUso.isEmpty())
        item["fecha_uso"] = fUso;
      item["estado"] = estadoStr;
      item["tienda"] = q.value("nombre_tienda").toString();

      importeTotal += cant;
      valesArray.append(item);
    }
  } else {
    qDebug() << "toolConsultarValesClientes SQL Error:" << q.lastError().text();
    res["error"] =
        "Error al consultar la base de datos de vales: " + q.lastError().text();
    return res;
  }

  res["tipo_resultado"] = "vales_clientes";
  res["filtro_estado"] = (estadoVal == 1)
                             ? "pendientes_de_canje"
                             : (estadoVal == 2 ? "usados" : "todos");
  if (!clienteFiltro.isEmpty())
    res["filtro_cliente"] = clienteFiltro;
  res["total_vales_encontrados"] = valesArray.size();
  res["importe_total_acumulado"] = QString::number(importeTotal, 'f', 2) + " €";
  res["vales"] = valesArray;

  return res;
}

/**
 * @brief Consulta encargos de clientes directamente en la base de datos local y/o remota de cada tienda.
 * No requiere tabla en la nube; conecta puntualmente a las tiendas accesibles en red.
 */
QJsonObject AsistenteIA::toolConsultarEncargosClientes(const QJsonObject &args) {
  QJsonObject res;

  if (conf && conf->permisos() &&
      !conf->permisos()->tiene("clientes") &&
      !conf->permisos()->tiene("encargos")) {
    res["error"] = "Permiso denegado: El usuario activo no tiene autorización "
                   "para consultar encargos de clientes.";
    return res;
  }

  QString estadoFiltro = args.value("estado").toString().trimmed().toLower();
  if (estadoFiltro.isEmpty()) {
    estadoFiltro = "pendientes";
  }
  QString tiendaFiltro = args.value("tienda").toString().trimmed();
  QString clienteFiltro = args.value("cliente").toString().trimmed();
  QString productoFiltro = args.value("producto").toString().trimmed();
  QString fechaInicio = args.value("fecha_inicio").toString().trimmed();
  QString fechaFin = args.value("fecha_fin").toString().trimmed();
  int limite = args.value("limite").toInt(30);
  if (limite <= 0 || limite > 100) {
    limite = 30;
  }

  struct TiendaConnInfo {
    int id = 0;
    QString nombre;
    QString ip;
    QString puerto;
    QString bd;
    QString usuario;
    QString password;
    QString sslCa;
    bool esLocal = false;
  };

  QList<TiendaConnInfo> objetivos;
  int idTiendaLocal = conf ? conf->getIdTienda() : 1;
  bool soloLocal = (tiendaFiltro.compare("local", Qt::CaseInsensitive) == 0);

  if (soloLocal) {
    TiendaConnInfo tLoc;
    tLoc.id = idTiendaLocal;
    tLoc.nombre = "Tienda Local";
    tLoc.esLocal = true;
    objetivos.append(tLoc);
  } else {
    QSqlDatabase dbMeta =
        (QSqlDatabase::contains(SyncManager::CONEXION_NUBE) &&
         QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen())
            ? QSqlDatabase::database(SyncManager::CONEXION_NUBE)
            : obtenerBaseDatos();

    QList<int> idsFiltrados = resolverIdsTiendasFiltro(tiendaFiltro);
    if (dbMeta.isOpen()) {
      QSqlQuery qT(dbMeta);
      if (qT.exec("SELECT id, nombre, ip, puerto, baseDatos, usuario, password, ssl_ca FROM tiendas ORDER BY id")) {
        while (qT.next()) {
          int idT = qT.value("id").toInt();
          QString nomT = qT.value("nombre").toString().trimmed();
          if (!idsFiltrados.isEmpty() && !idsFiltrados.contains(idT)) {
            continue;
          }
          TiendaConnInfo info;
          info.id = idT;
          info.nombre = nomT.isEmpty() ? QString("Tienda %1").arg(idT) : nomT;
          info.ip = qT.value("ip").toString().trimmed();
          info.puerto = qT.value("puerto").toString().trimmed();
          if (info.puerto.isEmpty() || info.puerto == "0") {
            info.puerto = "3306";
          }
          info.bd = qT.value("baseDatos").toString().trimmed();
          if (info.bd.isEmpty()) {
            info.bd = "tiendaNueva";
          }
          info.usuario = qT.value("usuario").toString().trimmed();
          info.password = qT.value("password").toString();
          info.sslCa = qT.value("ssl_ca").toString().trimmed();
          info.esLocal = (idT == idTiendaLocal);
          if (info.esLocal || (!info.ip.isEmpty() && !info.usuario.isEmpty())) {
            objetivos.append(info);
          }
        }
      }
    }

    if (objetivos.isEmpty()) {
      TiendaConnInfo tLoc;
      tLoc.id = idTiendaLocal;
      tLoc.nombre = "Tienda Local";
      tLoc.esLocal = true;
      objetivos.append(tLoc);
    }
  }

  QJsonArray encargosArray;
  QJsonArray resumenTiendas;
  QJsonArray tiendasConsultadas;
  QJsonArray tiendasNoDisponibles;
  QList<QPair<QString, QJsonObject>> ordenados;

  for (const TiendaConnInfo &t : objetivos) {
    QString connUsar;
    bool esTemporal = false;

    if (t.esLocal) {
      connUsar = conf ? conf->getConexionLocal() : "DB";
      if (connUsar.isEmpty()) {
        connUsar = "DB";
      }
    } else if (QSqlDatabase::contains(t.nombre) &&
               QSqlDatabase::database(t.nombre).isOpen()) {
      connUsar = t.nombre;
    } else {
      QString tmpConn = QString("TMP_IA_ENC_%1").arg(t.id);
      if (QSqlDatabase::contains(tmpConn)) {
        if (QSqlDatabase::database(tmpConn).isOpen()) {
          connUsar = tmpConn;
          esTemporal = true;
        } else {
          QSqlDatabase::removeDatabase(tmpConn);
        }
      }
      if (connUsar.isEmpty() &&
          createConnection(t.ip, t.puerto, t.bd, t.usuario, t.password, tmpConn, t.sslCa)) {
        connUsar = tmpConn;
        esTemporal = true;
      }
    }

    if (connUsar.isEmpty() || !QSqlDatabase::contains(connUsar) ||
        !QSqlDatabase::database(connUsar).isOpen()) {
      tiendasNoDisponibles.append(t.nombre);
      continue;
    }

    tiendasConsultadas.append(t.nombre);
    int countTienda = 0;

    {
      QSqlDatabase dbT = QSqlDatabase::database(connUsar);
      QString sql =
          "SELECT e.id_encargo, e.id_cliente, e.cod_articulo, e.cantidad, "
          "DATE_FORMAT(e.fecha_encargo, '%Y-%m-%d') AS fecha_str, "
          "DATE_FORMAT(e.fecha_encargo, '%Y-%m-%d %H:%i:%s') AS fecha_orden, "
          "COALESCE(e.notas, '') AS notas, COALESCE(e.empleado, '') AS empleado, "
          "e.anticipo, e.estado, COALESCE(e.forma_pago, '') AS forma_pago, "
          "COALESCE(c.nombre, '') AS cli_nombre, "
          "COALESCE(c.apellidos, '') AS cli_apellidos, "
          "COALESCE(c.telefono, '') AS cli_telefono, "
          "COALESCE(a.descripcion, '') AS art_desc "
          "FROM encargos e "
          "LEFT JOIN clientes c ON e.id_cliente = c.idCliente "
          "LEFT JOIN articulos a ON e.cod_articulo = a.cod "
          "WHERE 1=1 ";

      if (estadoFiltro == "pendientes" || estadoFiltro == "activos") {
        sql += "AND e.estado IN ('Pendiente', 'Recibido') ";
      } else if (estadoFiltro == "pendiente") {
        sql += "AND e.estado = 'Pendiente' ";
      } else if (estadoFiltro == "recibido" || estadoFiltro == "recibidos") {
        sql += "AND e.estado = 'Recibido' ";
      } else if (estadoFiltro == "entregado" || estadoFiltro == "entregados") {
        sql += "AND e.estado = 'Entregado' ";
      } else if (estadoFiltro == "cancelado" || estadoFiltro == "cancelados") {
        sql += "AND e.estado = 'Cancelado' ";
      }

      if (!fechaInicio.isEmpty()) {
        sql += "AND DATE(e.fecha_encargo) >= :fi ";
      }
      if (!fechaFin.isEmpty()) {
        sql += "AND DATE(e.fecha_encargo) <= :ff ";
      }
      if (!clienteFiltro.isEmpty()) {
        sql += "AND (c.nombre LIKE :cli OR c.apellidos LIKE :cli OR c.telefono LIKE :cli OR e.id_cliente = :cliId) ";
      }
      if (!productoFiltro.isEmpty()) {
        sql += "AND (e.cod_articulo LIKE :prod OR a.descripcion LIKE :prod OR "
               "EXISTS (SELECT 1 FROM encargos_lineas el WHERE el.id_encargo = e.id_encargo "
               "AND (el.cod_articulo LIKE :prod OR el.descripcion LIKE :prod))) ";
      }

      sql += QString("ORDER BY e.fecha_encargo DESC, e.id_encargo DESC LIMIT %1").arg(limite);

      QSqlQuery q(dbT);
      q.prepare(sql);
      if (!fechaInicio.isEmpty())
        q.bindValue(":fi", fechaInicio);
      if (!fechaFin.isEmpty())
        q.bindValue(":ff", fechaFin);
      if (!clienteFiltro.isEmpty()) {
        q.bindValue(":cli", "%" + clienteFiltro + "%");
        q.bindValue(":cliId", clienteFiltro.toInt());
      }
      if (!productoFiltro.isEmpty()) {
        q.bindValue(":prod", "%" + productoFiltro + "%");
      }

      if (q.exec()) {
        while (q.next()) {
          int idEnc = q.value("id_encargo").toInt();
          QString nomCli = (q.value("cli_nombre").toString() + " " + q.value("cli_apellidos").toString()).trimmed();
          if (nomCli.isEmpty()) {
            nomCli = QString("Cliente #%1").arg(q.value("id_cliente").toInt());
          }

          QJsonArray lineasArr;
          QSqlQuery qLin(dbT);
          qLin.prepare("SELECT cod_articulo, descripcion, cantidad, pvp FROM encargos_lineas WHERE id_encargo = ? ORDER BY id ASC");
          qLin.addBindValue(idEnc);
          if (qLin.exec()) {
            while (qLin.next()) {
              QJsonObject lObj;
              lObj["codigo"] = qLin.value("cod_articulo").toString();
              lObj["descripcion"] = qLin.value("descripcion").toString();
              lObj["cantidad"] = qLin.value("cantidad").toInt();
              lObj["pvp"] = QString::number(qLin.value("pvp").toDouble(), 'f', 2) + " €";
              lineasArr.append(lObj);
            }
          }

          // Fallback si el encargo antiguo se guardó solo en cabecera sin líneas en encargos_lineas
          if (lineasArr.isEmpty()) {
            QJsonObject lObj;
            lObj["codigo"] = q.value("cod_articulo").toString();
            QString descArt = q.value("art_desc").toString().trimmed();
            lObj["descripcion"] = descArt.isEmpty() ? q.value("cod_articulo").toString() : descArt;
            lObj["cantidad"] = q.value("cantidad").toInt();
            lineasArr.append(lObj);
          }

          QJsonObject encObj;
          encObj["id_encargo"] = idEnc;
          encObj["tienda"] = t.nombre;
          encObj["fecha"] = q.value("fecha_str").toString();
          encObj["estado"] = q.value("estado").toString();
          encObj["cliente"] = nomCli;
          QString tel = q.value("cli_telefono").toString().trimmed();
          if (!tel.isEmpty()) {
            encObj["telefono"] = tel;
          }
          encObj["anticipo"] = QString::number(q.value("anticipo").toDouble(), 'f', 2) + " €";
          QString fp = q.value("forma_pago").toString().trimmed();
          if (!fp.isEmpty()) {
            encObj["forma_pago"] = fp;
          }
          QString emp = q.value("empleado").toString().trimmed();
          if (!emp.isEmpty()) {
            encObj["empleado"] = emp;
          }
          QString notas = q.value("notas").toString().trimmed();
          if (!notas.isEmpty()) {
            encObj["notas"] = notas;
          }
          encObj["articulos"] = lineasArr;

          ordenados.append(qMakePair(q.value("fecha_orden").toString(), encObj));
          countTienda++;
        }
      } else {
        qWarning() << "toolConsultarEncargosClientes SQL Error (" << t.nombre << "):" << q.lastError().text();
      }
    }

    QJsonObject resT;
    resT["tienda"] = t.nombre;
    resT["encargos_encontrados"] = countTienda;
    resumenTiendas.append(resT);

    if (esTemporal) {
      {
        QSqlDatabase dbTmp = QSqlDatabase::database(connUsar);
        if (dbTmp.isOpen()) {
          dbTmp.close();
        }
      }
      QSqlDatabase::removeDatabase(connUsar);
    }
  }

  std::sort(ordenados.begin(), ordenados.end(),
            [](const QPair<QString, QJsonObject> &a, const QPair<QString, QJsonObject> &b) {
              return a.first > b.first;
            });

  for (int i = 0; i < ordenados.size() && i < limite; ++i) {
    encargosArray.append(ordenados.at(i).second);
  }

  res["tipo_resultado"] = "encargos_clientes";
  res["filtro_estado"] = estadoFiltro;
  if (!tiendaFiltro.isEmpty())
    res["filtro_tienda"] = tiendaFiltro;
  if (!clienteFiltro.isEmpty())
    res["filtro_cliente"] = clienteFiltro;
  if (!productoFiltro.isEmpty())
    res["filtro_producto"] = productoFiltro;
  res["total_encargos"] = ordenados.size();
  res["tiendas_consultadas"] = tiendasConsultadas;
  if (!tiendasNoDisponibles.isEmpty()) {
    res["tiendas_no_disponibles"] = tiendasNoDisponibles;
  }
  res["resumen_por_tienda"] = resumenTiendas;
  res["encargos"] = encargosArray;

  return res;
}

/**
 * @brief Consulta facturas de proveedores en la nube (facturas_nube) o en local (facturas),
 * con filtros de pago, vencimiento, proveedor, número de factura o importe, y KPIs acumulados.
 */
QJsonObject AsistenteIA::toolConsultarFacturasProveedores(const QJsonObject &args) {
  QJsonObject res;

  if (conf && conf->permisos() &&
      !conf->permisos()->tiene("facturas") &&
      !conf->permisos()->tiene("proveedores")) {
    res["error"] = "Permiso denegado: El usuario activo no tiene autorización "
                   "para consultar facturas de proveedores.";
    return res;
  }

  QString estadoFiltro = args.value("estado").toString().trimmed().toLower();
  QString tiendaFiltro = args.value("tienda").toString().trimmed();
  QString proveedorFiltro = args.value("proveedor").toString().trimmed();
  QString numFactura = args.value("numero_factura").toString().trimmed();
  if (numFactura.isEmpty()) {
    numFactura = args.value("nFactura").toString().trimmed();
  }
  double importeFiltro = args.value("importe").toDouble(0.0);
  bool tieneImporte = args.contains("importe") && importeFiltro != 0.0;
  QString fechaInicio = args.value("fecha_inicio").toString().trimmed();
  QString fechaFin = args.value("fecha_fin").toString().trimmed();
  QString filtrarPor = args.value("filtrar_por").toString().trimmed().toLower();
  int limite = args.value("limite").toInt(40);
  if (limite <= 0 || limite > 150) {
    limite = 40;
  }

  // Si el estado viene vacío y no se busca una factura concreta por nº/importe, inferir intención del mensaje
  if (estadoFiltro.isEmpty()) {
    QString ctx = obtenerUltimoTextoUsuario().toLower();
    if (ctx.contains("vencid")) {
      estadoFiltro = "vencidas";
    } else if (ctx.contains("pendient") || ctx.contains("sin pagar") ||
               ctx.contains("por pagar") || ctx.contains("faltan") || ctx.contains("debo")) {
      estadoFiltro = "pendientes";
    } else if (ctx.contains("pagada")) {
      estadoFiltro = "pagadas";
    } else {
      estadoFiltro = "todas";
    }
  }

  bool forzarLocal = (tiendaFiltro.compare("local", Qt::CaseInsensitive) == 0);
  bool usarNube = !forzarLocal &&
                  QSqlDatabase::contains(SyncManager::CONEXION_NUBE) &&
                  QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen();

  QSqlDatabase db = usarNube ? QSqlDatabase::database(SyncManager::CONEXION_NUBE) : obtenerBaseDatos();
  if (!db.isOpen()) {
    res["error"] = "Base de datos no disponible para consultar facturas.";
    return res;
  }

  QString tabla = usarNube ? "facturas_nube" : "facturas";
  int idTiendaFiltro = usarNube ? resolverIdTiendaFiltro(tiendaFiltro) : 0;

  QStringList condiciones;
  if (usarNube && idTiendaFiltro > 0) {
    condiciones << QString("f.id_tienda = %1").arg(idTiendaFiltro);
  }

  if (estadoFiltro.contains("pendient") || estadoFiltro.contains("sin pagar")) {
    condiciones << "f.pagada = 0";
  } else if (estadoFiltro.contains("pagad")) {
    condiciones << "f.pagada = 1";
  } else if (estadoFiltro.contains("vencid")) {
    condiciones << "f.pagada = 0 AND f.vencimiento < CURDATE()";
  } else if (estadoFiltro.contains("7")) {
    condiciones << "f.pagada = 0 AND f.vencimiento >= CURDATE() AND f.vencimiento <= DATE_ADD(CURDATE(), INTERVAL 7 DAY)";
  } else if (estadoFiltro.contains("30")) {
    condiciones << "f.pagada = 0 AND f.vencimiento >= CURDATE() AND f.vencimiento <= DATE_ADD(CURDATE(), INTERVAL 30 DAY)";
  }

  QString colFecha = (filtrarPor == "vencimiento") ? "f.vencimiento" : "f.fechaFactura";
  if (!fechaInicio.isEmpty()) {
    condiciones << QString("%1 >= :fi").arg(colFecha);
  }
  if (!fechaFin.isEmpty()) {
    condiciones << QString("%1 <= :ff").arg(colFecha);
  }
  if (!proveedorFiltro.isEmpty()) {
    condiciones << "(p.nombre LIKE :prov OR f.idProveedor = :provId)";
  }
  if (!numFactura.isEmpty()) {
    condiciones << "f.nFactura LIKE :nfac";
  }
  if (tieneImporte) {
    condiciones << "(ABS(f.total - :imp) < 0.02 OR ABS(f.totalBase - :imp) < 0.02)";
  }

  QString whereClause = condiciones.isEmpty() ? "" : ("WHERE " + condiciones.join(" AND "));

  auto bindParams = [&](QSqlQuery &q) {
    if (!fechaInicio.isEmpty())
      q.bindValue(":fi", fechaInicio);
    if (!fechaFin.isEmpty())
      q.bindValue(":ff", fechaFin);
    if (!proveedorFiltro.isEmpty()) {
      q.bindValue(":prov", "%" + proveedorFiltro + "%");
      q.bindValue(":provId", proveedorFiltro.toInt());
    }
    if (!numFactura.isEmpty())
      q.bindValue(":nfac", "%" + numFactura + "%");
    if (tieneImporte)
      q.bindValue(":imp", importeFiltro);
  };

  // 1. Consulta agregada para KPIs totales y desglose por tienda
  QString sqlAgg = QString(
      "SELECT %1, "
      "COUNT(*) AS n_total, COALESCE(SUM(f.total), 0) AS imp_total, "
      "SUM(CASE WHEN f.pagada = 0 THEN 1 ELSE 0 END) AS n_pend, "
      "COALESCE(SUM(CASE WHEN f.pagada = 0 THEN f.total ELSE 0 END), 0) AS imp_pend, "
      "SUM(CASE WHEN f.pagada = 0 AND f.vencimiento < CURDATE() THEN 1 ELSE 0 END) AS n_venc, "
      "COALESCE(SUM(CASE WHEN f.pagada = 0 AND f.vencimiento < CURDATE() THEN f.total ELSE 0 END), 0) AS imp_venc, "
      "SUM(CASE WHEN f.pagada = 0 AND f.vencimiento >= CURDATE() AND f.vencimiento <= DATE_ADD(CURDATE(), INTERVAL 7 DAY) THEN 1 ELSE 0 END) AS n_p7, "
      "COALESCE(SUM(CASE WHEN f.pagada = 0 AND f.vencimiento >= CURDATE() AND f.vencimiento <= DATE_ADD(CURDATE(), INTERVAL 7 DAY) THEN f.total ELSE 0 END), 0) AS imp_p7, "
      "SUM(CASE WHEN f.pagada = 1 THEN 1 ELSE 0 END) AS n_pag, "
      "COALESCE(SUM(CASE WHEN f.pagada = 1 THEN f.total ELSE 0 END), 0) AS imp_pag "
      "FROM %2 f "
      "LEFT JOIN proveedores p ON f.idProveedor = p.idProveedor "
      "%3 "
      "%4 %5")
      .arg(usarNube ? "f.id_tienda, COALESCE(t.nombre, CONCAT('Tienda ', f.id_tienda)) AS nombre_tienda"
                    : "0 AS id_tienda, 'Tienda Local' AS nombre_tienda",
           tabla,
           usarNube ? "LEFT JOIN tiendas t ON f.id_tienda = t.id" : "",
           whereClause,
           usarNube ? "GROUP BY f.id_tienda, t.nombre ORDER BY f.id_tienda" : "");

  QSqlQuery qAgg(db);
  qAgg.prepare(sqlAgg);
  bindParams(qAgg);

  int totDocs = 0, totPend = 0, totVenc = 0, totP7 = 0, totPag = 0;
  double sumDocs = 0.0, sumPend = 0.0, sumVenc = 0.0, sumP7 = 0.0, sumPag = 0.0;
  QJsonArray resumenTiendas;

  if (qAgg.exec()) {
    while (qAgg.next()) {
      int nT = qAgg.value("n_total").toInt();
      double sT = qAgg.value("imp_total").toDouble();
      int nP = qAgg.value("n_pend").toInt();
      double sP = qAgg.value("imp_pend").toDouble();
      int nV = qAgg.value("n_venc").toInt();
      double sV = qAgg.value("imp_venc").toDouble();
      int n7 = qAgg.value("n_p7").toInt();
      double s7 = qAgg.value("imp_p7").toDouble();
      int nG = qAgg.value("n_pag").toInt();
      double sG = qAgg.value("imp_pag").toDouble();

      totDocs += nT; sumDocs += sT;
      totPend += nP; sumPend += sP;
      totVenc += nV; sumVenc += sV;
      totP7 += n7; sumP7 += s7;
      totPag += nG; sumPag += sG;

      if (usarNube) {
        QJsonObject rt;
        rt["tienda"] = qAgg.value("nombre_tienda").toString();
        rt["total_facturas"] = nT;
        rt["importe_total"] = QString::number(sT, 'f', 2) + " €";
        rt["pendientes"] = nP;
        rt["importe_pendiente"] = QString::number(sP, 'f', 2) + " €";
        rt["vencidas"] = nV;
        rt["importe_vencido"] = QString::number(sV, 'f', 2) + " €";
        resumenTiendas.append(rt);
      }
    }
  } else {
    qWarning() << "toolConsultarFacturasProveedores Agg Error:" << qAgg.lastError().text();
    res["error"] = "Error al consultar facturas: " + qAgg.lastError().text();
    return res;
  }

  // 2. Consulta detallada de facturas con límite
  bool ordenarPorVto = estadoFiltro.contains("pendient") || estadoFiltro.contains("vencid") ||
                       estadoFiltro.contains("7") || estadoFiltro.contains("30") ||
                       filtrarPor == "vencimiento";
  QString orderBy = ordenarPorVto ? "ORDER BY f.vencimiento ASC, f.fechaFactura DESC"
                                  : "ORDER BY f.fechaFactura DESC, f.idProveedor ASC";

  QString sqlDet = QString(
      "SELECT f.nFactura, DATE_FORMAT(f.fechaFactura, '%Y-%m-%d') AS fecha_str, "
      "DATE_FORMAT(f.vencimiento, '%Y-%m-%d') AS vto_str, "
      "DATEDIFF(f.vencimiento, CURDATE()) AS dias_vto, "
      "f.totalBase, f.totalIva, f.totalRe, f.total, f.pagada, COALESCE(f.notas, '') AS notas, "
      "COALESCE(p.nombre, CONCAT('Proveedor #', f.idProveedor)) AS proveedor_nombre, "
      "%1 "
      "FROM %2 f "
      "LEFT JOIN proveedores p ON f.idProveedor = p.idProveedor "
      "%3 %4 %5 LIMIT %6")
      .arg(usarNube ? "COALESCE(t.nombre, CONCAT('Tienda ', f.id_tienda)) AS tienda_nombre"
                    : "'Tienda Local' AS tienda_nombre",
           tabla,
           usarNube ? "LEFT JOIN tiendas t ON f.id_tienda = t.id" : "",
           whereClause,
           orderBy)
      .arg(limite);

  QSqlQuery qDet(db);
  qDet.prepare(sqlDet);
  bindParams(qDet);

  QJsonArray facturasArr;
  if (qDet.exec()) {
    while (qDet.next()) {
      QJsonObject fObj;
      int pagada = qDet.value("pagada").toInt();
      int diasVto = qDet.value("dias_vto").toInt();

      QString estadoPago;
      if (pagada == 1) {
        estadoPago = "Pagada";
      } else if (diasVto < 0) {
        estadoPago = QString("Vencida (hace %1 días)").arg(-diasVto);
      } else if (diasVto == 0) {
        estadoPago = "Pendiente (vence hoy)";
      } else {
        estadoPago = QString("Pendiente (vence en %1 días)").arg(diasVto);
      }

      fObj["numero_factura"] = qDet.value("nFactura").toString();
      fObj["fecha_factura"] = qDet.value("fecha_str").toString();
      fObj["vencimiento"] = qDet.value("vto_str").toString();
      fObj["proveedor"] = qDet.value("proveedor_nombre").toString();
      fObj["tienda"] = qDet.value("tienda_nombre").toString();
      fObj["base"] = QString::number(qDet.value("totalBase").toDouble(), 'f', 2) + " €";
      fObj["iva"] = QString::number(qDet.value("totalIva").toDouble(), 'f', 2) + " €";
      fObj["re"] = QString::number(qDet.value("totalRe").toDouble(), 'f', 2) + " €";
      fObj["total"] = QString::number(qDet.value("total").toDouble(), 'f', 2) + " €";
      fObj["pagada"] = (pagada == 1);
      fObj["estado_pago"] = estadoPago;
      QString notas = qDet.value("notas").toString().trimmed();
      if (!notas.isEmpty()) {
        fObj["notas"] = notas;
      }
      facturasArr.append(fObj);
    }
  } else {
    qWarning() << "toolConsultarFacturasProveedores Det Error:" << qDet.lastError().text();
  }

  res["tipo_resultado"] = "facturas_proveedores";
  res["origen_datos"] = usarNube ? "nube" : "local";
  res["filtro_estado"] = estadoFiltro;
  if (!tiendaFiltro.isEmpty())
    res["filtro_tienda"] = tiendaFiltro;
  if (!proveedorFiltro.isEmpty())
    res["filtro_proveedor"] = proveedorFiltro;
  if (!numFactura.isEmpty())
    res["filtro_numero_factura"] = numFactura;

  QJsonObject resumenGlobal;
  resumenGlobal["total_facturas"] = totDocs;
  resumenGlobal["importe_total"] = QString::number(sumDocs, 'f', 2) + " €";
  resumenGlobal["pendientes"] = totPend;
  resumenGlobal["importe_pendiente"] = QString::number(sumPend, 'f', 2) + " €";
  resumenGlobal["vencidas"] = totVenc;
  resumenGlobal["importe_vencido"] = QString::number(sumVenc, 'f', 2) + " €";
  resumenGlobal["vencen_proximos_7_dias"] = totP7;
  resumenGlobal["importe_proximos_7_dias"] = QString::number(sumP7, 'f', 2) + " €";
  resumenGlobal["pagadas"] = totPag;
  resumenGlobal["importe_pagado"] = QString::number(sumPag, 'f', 2) + " €";

  res["resumen_global"] = resumenGlobal;
  if (usarNube) {
    res["resumen_por_tienda"] = resumenTiendas;
  }
  res["facturas_mostradas"] = facturasArr.size();
  res["facturas"] = facturasArr;

  return res;
}

// ─────────────────────────────────────────────────────────────────────────────
// Gestión de Logs de Peticiones, Auditoría y Feedback de Respuestas
// ─────────────────────────────────────────────────────────────────────────────

/**
 * @brief Asegura que la tabla ia_logs_peticiones exista delegando en
 * baseDatos::crearTablasIA.
 */
void AsistenteIA::asegurarTablaLogs() {
  QString conn = conf ? conf->getConexionLocal() : "DB";
  if (conn.isEmpty() || !QSqlDatabase::contains(conn))
    conn = "DB";
  if (QSqlDatabase::contains(conn)) {
    QSqlDatabase dbLocal = QSqlDatabase::database(conn);
    baseDatos::crearTablasIA(dbLocal);
  }
}

/**
 * @brief Guarda un registro de interacción con la IA en la base local
 * (sincronizada automáticamente vía SyncManager).
 */
qint64 AsistenteIA::guardarLogPeticion(
    const QString &peticion, const QString &respuesta,
    const QStringList &herramientas, int tiempoMs, int idTienda,
    const QString &usuario, const QString &modelo, int esCorrecta,
    const QString &comentario, const QString &sugerencia) {
  asegurarTablaLogs();
  qint64 idGenerado = 0;
  QDate hoy = QDate::currentDate();
  QTime ahora = QTime::currentTime();
  QString fechaStr = hoy.toString("yyyy-MM-dd");
  QString horaStr = ahora.toString("hh:mm:ss");
  QString toolsStr = herramientas.join(", ");

  QSqlDatabase dbLocal =
      QSqlDatabase::database(conf ? conf->getConexionLocal() : "DB");
  if (dbLocal.isOpen()) {
    QSqlQuery q(dbLocal);
    q.prepare("INSERT INTO ia_logs_peticiones "
              "(id_tienda, usuario, modelo, peticion, respuesta, "
              "herramientas_usadas, tiempo_ms, fecha, hora, es_correcta, "
              "comentario_feedback, sugerencia_mejora) "
              "VALUES (:tienda, :usu, :mod, :pet, :resp, :tools, :ms, :fec, "
              ":hor, :corr, :com, :sug)");
    q.bindValue(":tienda", idTienda);
    q.bindValue(":usu", usuario);
    q.bindValue(":mod", modelo);
    q.bindValue(":pet", peticion);
    q.bindValue(":resp", respuesta);
    q.bindValue(":tools", toolsStr);
    q.bindValue(":ms", tiempoMs);
    q.bindValue(":fec", fechaStr);
    q.bindValue(":hor", horaStr);
    q.bindValue(":corr", esCorrecta);
    q.bindValue(":com", comentario);
    q.bindValue(":sug", sugerencia);

    if (q.exec()) {
      idGenerado = q.lastInsertId().toLongLong();
    } else {
      qDebug() << "AsistenteIA: Error al guardar log en local:"
               << q.lastError().text();
    }
  }

  return idGenerado;
}

/**
 * @brief Actualiza la evaluación (1: correcta, -1: incorrecta) y comentarios de
 * un log de IA tanto en la base de datos local como en la nube central.
 */
bool AsistenteIA::registrarFeedback(qint64 idLog, int evaluacion,
                                    const QString &comentario,
                                    const QString &sugerencia) {
  if (idLog <= 0)
    return false;
  bool exito = false;

  int idTienda = 0;
  QString fechaLog, horaLog;

  QSqlDatabase dbLocal =
      QSqlDatabase::database(conf ? conf->getConexionLocal() : "DB");
  if (dbLocal.isOpen()) {
    // Recuperar metadatos para correlacionar exactamente con la nube
    QSqlQuery qSel(dbLocal);
    qSel.prepare("SELECT id_tienda, DATE_FORMAT(fecha, '%Y-%m-%d'), hora FROM "
                 "ia_logs_peticiones WHERE id = :id");
    qSel.bindValue(":id", idLog);
    if (qSel.exec() && qSel.next()) {
      idTienda = qSel.value(0).toInt();
      fechaLog = qSel.value(1).toString();
      horaLog = qSel.value(2).toString();
    }

    QSqlQuery q(dbLocal);
    q.prepare(
        "UPDATE ia_logs_peticiones SET es_correcta = :eval, "
        "comentario_feedback = :com, sugerencia_mejora = :sug WHERE id = :id");
    q.bindValue(":eval", evaluacion);
    q.bindValue(":com", comentario);
    q.bindValue(":sug", sugerencia);
    q.bindValue(":id", idLog);
    if (q.exec() && q.numRowsAffected() > 0) {
      exito = true;
    }
  }

  QSqlDatabase dbNube = obtenerBaseDatosNube();
  if (dbNube.isOpen()) {
    QSqlQuery qN(dbNube);
    if (idTienda > 0 && !fechaLog.isEmpty() && !horaLog.isEmpty()) {
      qN.prepare("UPDATE ia_logs_peticiones SET es_correcta = :eval, "
                 "comentario_feedback = :com, sugerencia_mejora = :sug "
                 "WHERE (id = :id AND id_tienda = :t) OR (id_tienda = :t2 AND "
                 "fecha = :fec AND hora = :hor)");
      qN.bindValue(":eval", evaluacion);
      qN.bindValue(":com", comentario);
      qN.bindValue(":sug", sugerencia);
      qN.bindValue(":id", idLog);
      qN.bindValue(":t", idTienda);
      qN.bindValue(":t2", idTienda);
      qN.bindValue(":fec", fechaLog);
      qN.bindValue(":hor", horaLog);
    } else {
      qN.prepare("UPDATE ia_logs_peticiones SET es_correcta = :eval, "
                 "comentario_feedback = :com, sugerencia_mejora = :sug WHERE "
                 "id = :id");
      qN.bindValue(":eval", evaluacion);
      qN.bindValue(":com", comentario);
      qN.bindValue(":sug", sugerencia);
      qN.bindValue(":id", idLog);
    }
    if (qN.exec() && qN.numRowsAffected() > 0) {
      exito = true;
    }
  }

  return exito;
}

/**
 * @brief Obtiene la lista de registros de logs filtrados para auditoría y
 * visualización.
 */
QList<QVariantMap> AsistenteIA::obtenerLogs(int filtroEvaluacion,
                                            const QString &filtroTexto,
                                            const QString &fechaInicio,
                                            const QString &fechaFin,
                                            int limite) {
  QList<QVariantMap> lista;
  QSqlDatabase db;
  if (QSqlDatabase::contains(SyncManager::CONEXION_NUBE) &&
      QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen()) {
    db = QSqlDatabase::database(SyncManager::CONEXION_NUBE);
  } else {
    db = QSqlDatabase::database(conf ? conf->getConexionLocal() : "DB");
  }

  if (!db.isOpen())
    return lista;

  QString sql = "SELECT id, id_tienda, usuario, modelo, peticion, respuesta, "
                "herramientas_usadas, "
                "tiempo_ms, DATE_FORMAT(fecha, '%Y-%m-%d') as fecha_fmt, hora, "
                "es_correcta, "
                "COALESCE(comentario_feedback, '') as feedback, "
                "COALESCE(sugerencia_mejora, '') as sugerencia "
                "FROM ia_logs_peticiones WHERE 1=1 ";

  if (filtroEvaluacion != 99) {
    sql += QString("AND es_correcta = %1 ").arg(filtroEvaluacion);
  }
  if (!filtroTexto.isEmpty()) {
    sql += "AND (LOWER(peticion) LIKE :t1 OR LOWER(respuesta) LIKE :t2 OR "
           "LOWER(herramientas_usadas) LIKE :t3 OR LOWER(comentario_feedback) "
           "LIKE :t4) ";
  }
  if (!fechaInicio.isEmpty()) {
    sql += "AND fecha >= :f1 ";
  }
  if (!fechaFin.isEmpty()) {
    sql += "AND fecha <= :f2 ";
  }
  sql += QString("ORDER BY id DESC LIMIT %1").arg(limite);

  QSqlQuery q(db);
  q.prepare(sql);
  if (!filtroTexto.isEmpty()) {
    QString pat = "%" + filtroTexto.toLower() + "%";
    q.bindValue(":t1", pat);
    q.bindValue(":t2", pat);
    q.bindValue(":t3", pat);
    q.bindValue(":t4", pat);
  }
  if (!fechaInicio.isEmpty())
    q.bindValue(":f1", fechaInicio);
  if (!fechaFin.isEmpty())
    q.bindValue(":f2", fechaFin);

  if (q.exec()) {
    while (q.next()) {
      QVariantMap item;
      item["id"] = q.value("id").toLongLong();
      item["id_tienda"] = q.value("id_tienda").toInt();
      item["usuario"] = q.value("usuario").toString();
      item["modelo"] = q.value("modelo").toString();
      item["peticion"] = q.value("peticion").toString();
      item["respuesta"] = q.value("respuesta").toString();
      item["herramientas_usadas"] = q.value("herramientas_usadas").toString();
      item["tiempo_ms"] = q.value("tiempo_ms").toInt();
      item["fecha"] = q.value("fecha_fmt").toString();
      item["hora"] = q.value("hora").toString();
      item["es_correcta"] = q.value("es_correcta").toInt();
      item["comentario_feedback"] = q.value("feedback").toString();
      item["sugerencia_mejora"] = q.value("sugerencia").toString();
      lista.append(item);
    }
  }

  return lista;
}

/**
 * @brief Exporta un reporte estructurado en Markdown para analizar y crear
 * nuevas herramientas o mejoras de prompt.
 */
QString AsistenteIA::exportarReporteMejoras(int filtroEvaluacion) {
  QList<QVariantMap> logs =
      obtenerLogs(filtroEvaluacion, QString(), QString(), QString(), 500);
  QString rep;
  rep += "# 🛠️ Reporte de Diagnóstico y Mejoras para el Asistente IA "
         "(Antigravity)\n\n";
  rep += "> **Contexto para el Asistente IA (Antigravity / Desarrollador):**\n";
  rep += "> Este informe recopila interacciones reales del usuario con el "
         "asistente local del TPV, las herramientas invocadas y las "
         "evaluaciones recibidas.\n";
  rep += "> Utiliza este documento para:\n";
  rep += "> 1. Identificar consultas que fallaron por falta de herramientas y "
         "crear nuevas tools en `asistenteia.h` y `asistenteia.cpp`.\n";
  rep += "> 2. Detectar herramientas existentes que devolvieron datos "
         "incompletos o erróneos para corregir sus consultas SQL.\n";
  rep += "> 3. Refinar las instrucciones del prompt de sistema en "
         "`construirMensajeSistema()`.\n\n";
  rep += QString("- **Fecha de Generación:** %1 (formato yyyy-MM-dd)\n")
             .arg(QDate::currentDate().toString("yyyy-MM-dd"));
  rep +=
      QString("- **Total de Registros Analizados:** %1\n\n").arg(logs.size());

  int correctas = 0;
  int incorrectas = 0;
  int sinEvaluar = 0;

  for (const QVariantMap &l : logs) {
    int eval = l.value("es_correcta").toInt();
    if (eval == 1)
      correctas++;
    else if (eval == -1)
      incorrectas++;
    else
      sinEvaluar++;
  }

  rep += "## Resumen Global de Rendimiento\n\n";
  rep += QString("- ✅ **Respuestas Correctas:** %1\n").arg(correctas);
  rep += QString("- ❌ **Respuestas Incorrectas / Mejorables:** %1\n")
             .arg(incorrectas);
  rep += QString("- ⚪ **Sin Evaluar:** %1\n\n").arg(sinEvaluar);

  rep += "---\n\n";
  rep += "## Detalle de Peticiones y Casos de Prueba\n\n";

  int num = 1;
  for (const QVariantMap &l : logs) {
    int eval = l.value("es_correcta").toInt();
    if (eval == 1 && filtroEvaluacion == -1)
      continue; // Si se pidió solo fallos, saltar correctas

    QString icono = (eval == 1 ? "✅ Correcta"
                               : (eval == -1 ? "❌ Incorrecta / Mejorable"
                                             : "⚪ Sin evaluar"));
    rep += QString("### %1. Petición #%2 [%3] - Fecha: %4 %5\n\n")
               .arg(num++)
               .arg(l.value("id").toLongLong())
               .arg(icono)
               .arg(l.value("fecha").toString())
               .arg(l.value("hora").toString());

    rep += QString("- **Usuario / Tienda:** %1 (Tienda %2)\n")
               .arg(l.value("usuario").toString())
               .arg(l.value("id_tienda").toInt());
    rep += QString("- **Modelo:** `%1` | **Tiempo de Respuesta:** %2 ms\n")
               .arg(l.value("modelo").toString())
               .arg(l.value("tiempo_ms").toInt());
    rep += QString("- **Herramientas Usadas:** `%1`\n\n")
               .arg(l.value("herramientas_usadas").toString().isEmpty()
                        ? "Ninguna"
                        : l.value("herramientas_usadas").toString());

    rep += "**🗣️ Pregunta del Usuario:**\n";
    rep += "> " + l.value("peticion").toString().replace("\n", "\n> ") + "\n\n";

    rep += "**🤖 Respuesta Generada por la IA:**\n";
    rep += "```markdown\n" + l.value("respuesta").toString() + "\n```\n\n";

    QString fb = l.value("comentario_feedback").toString();
    if (!fb.isEmpty()) {
      rep += "**⚠️ Motivo / Qué falló (Feedback de Usuario):**\n";
      rep += "- " + fb + "\n\n";
    }
    QString sug = l.value("sugerencia_mejora").toString();
    if (!sug.isEmpty()) {
      rep += "**💡 Sugerencia de Nueva Herramienta o Ajuste:**\n";
      rep += "- " + sug + "\n\n";
    }

    rep += "---\n\n";
  }

  return rep;
}

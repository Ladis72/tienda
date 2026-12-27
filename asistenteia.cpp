#include "asistenteia_internal.h"
#include "gestoretiquetascatalogo.h"

/**
 * @brief Consulta las tiendas registradas en BD (priorizando la nube si está
 * abierta).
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
 * @brief Resuelve dinámicamente uno o varios IDs de tienda a partir del filtro
 * recibido.
 */
QList<int> resolverIdsTiendasFiltro(const QString &tiendaFiltro) {
  QList<int> ids;
  const QString tNorm = tiendaFiltro.trimmed().toLower();
  if (tNorm.isEmpty() || tNorm == "todas" || tNorm == "all" || tNorm == "red")
    return ids;

  const int idLocal =
      (conf && conf->getIdTienda() > 0) ? conf->getIdTienda() : 0;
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
  if (ids.isEmpty() &&
      (tNorm.contains("local") || tNorm.contains("sucursal")) && idLocal > 0) {
    ids.append(idLocal);
  }
  return ids;
}

/**
 * @brief Resuelve un único ID de tienda a partir del filtro (0 = todas/no
 * coincide).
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
  static bool s_tablasAseguradas = false;
  if (s_tablasAseguradas)
    return;
  QString conn = conf ? conf->getConexionLocal() : "DB";
  if (conn.isEmpty() || !QSqlDatabase::contains(conn))
    conn = "DB";
  if (QSqlDatabase::contains(conn)) {
    QSqlDatabase dbLocal = QSqlDatabase::database(conn);
    if (dbLocal.isOpen()) {
      baseDatos::crearTablasIA(dbLocal);
      s_tablasAseguradas = true;
    }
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
        q.prepare("INSERT INTO ia_config (id, modelo) VALUES (1, :modelo) "
                  "ON CONFLICT(id) DO UPDATE SET modelo = excluded.modelo, "
                  "updated_at = datetime('now', 'localtime')");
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
          "'top', o cliente: 'todos' junto con fecha_inicio/fecha_fin en "
          "formato yyyy-MM-dd y tienda opcional para listar todos los "
          "clientes que han comprado en un periodo, p. ej. 'qué clientes han "
          "comprado este mes'; usa 'desglosar_por_tienda: true' cuando pidan "
          "los resultados 'por tienda' o 'de todas por separado').\n"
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
          "'pendientes'/'pagadas'/'vencidas'/'proximos_7_dias'/"
          "'proximos_30_dias'/'todas', "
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
        txtContexto.contains("por pagar") ||
        txtContexto.contains("sin pagar") || txtContexto.contains("pagada") ||
        txtContexto.contains("pagar") || txtContexto.contains("debo") ||
        txtContexto.contains("deuda") || txtContexto.contains("recibido") ||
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
    bool pideEtiquetas =
        txtContexto.contains("etiqueta") || txtContexto.contains("tag") ||
        txtContexto.contains("sinonimo") || txtContexto.contains("alias") ||
        txtContexto.contains("woocommerce") || txtContexto.contains("sin gluten") ||
        txtContexto.contains("vegano") || txtContexto.contains("sin lactosa") ||
        txtContexto.contains("sin azucar") || txtContexto.contains("ecologico");
    if (pideEtiquetas) {
      herramientasPermitidas.insert("consultar_etiquetas_catalogo");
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

  // 1b. Tool: consultar_etiquetas_catalogo
  {
    QJsonObject func;
    func["name"] = "consultar_etiquetas_catalogo";
    func["description"] =
        "Consulta las etiquetas transversales de catálogo (WooCommerce e "
        "internas), sus sinónimos/alias y los artículos asignados a cada "
        "etiqueta. Si se indica el parámetro 'etiqueta', resuelve también "
        "sinónimos (ej. 'gluten free' -> 'Sin gluten') y devuelve los "
        "artículos con código, descripción, PVP y stock.";

    QJsonObject props;
    QJsonObject propEtiqueta;
    propEtiqueta["type"] = "string";
    propEtiqueta["description"] =
        "Nombre o sinónimo de la etiqueta a consultar (opcional). Si se omite, "
        "devuelve el listado de todas las etiquetas con sus contadores.";
    props["etiqueta"] = propEtiqueta;

    QJsonObject propGrupo;
    propGrupo["type"] = "string";
    propGrupo["description"] =
        "Filtrar listado de etiquetas por grupo (ej. 'Dieta y alérgenos').";
    props["grupo"] = propGrupo;

    QJsonObject propSoloWeb;
    propSoloWeb["type"] = "boolean";
    propSoloWeb["description"] =
        "Si es true, muestra únicamente etiquetas visibles en WooCommerce.";
    props["solo_web"] = propSoloWeb;

    QJsonObject propLim;
    propLim["type"] = "integer";
    propLim["description"] =
        "Máximo de artículos a devolver cuando se filtra por etiqueta (defecto 50, máx 100).";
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
        "listado completo de clientes que han comprado en un periodo concreto "
        "('todos' con fecha_inicio y fecha_fin), el ranking de clientes con "
        "mayor volumen de compras/gasto ('top', 'ranking'), o los compradores "
        "de "
        "una marca/producto ('Kenoi').";

    QJsonObject props;
    QJsonObject propCli;
    propCli["type"] = "string";
    propCli["description"] =
        "Nombre del cliente (ej. 'Sonsoles'), 'todos' para listar todos los "
        "clientes que compraron en un periodo, 'top'/'ranking' para ranking de "
        "mayores compradores, o marca/producto (ej. 'Kenoi')";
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

    QJsonObject propTienda;
    propTienda["type"] = "string";
    propTienda["description"] =
        "Nombre de la tienda opcional (ej. 'Emeicjac', 'Casablanca', "
        "'Cervantes') o 'todas'";
    props["tienda"] = propTienda;

    QJsonObject propLim;
    propLim["type"] = "integer";
    propLim["description"] =
        "Número máximo de artículos o clientes a devolver (por defecto 50 al "
        "listar todos los clientes de un periodo con 'todos', máximo 100, o "
        "10 en rankings/artículos)";
    props["limite"] = propLim;

    QJsonObject propDesgloseTienda;
    propDesgloseTienda["type"] = "boolean";
    propDesgloseTienda["description"] =
        "Si es true, devuelve el ranking o listado de clientes desglosado "
        "por cada tienda de la red en una sola consulta (útil para 'por "
        "tienda' o 'de todas por separado')";
    props["desglosar_por_tienda"] = propDesgloseTienda;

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
        "'horas' (franjas horarias: 10:00-11:00, etc.) o 'productos' "
        "(productos "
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
        "Consulta y lista pedidos, albaranes y facturas de compra a "
        "proveedores "
        "externos (con número de factura, fecha, tienda, proveedor e "
        "importes). "
        "Es la herramienta principal para listar facturas o compras realizadas "
        "a "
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
        "Busca líneas de compra de un producto o artículo específico (por EAN "
        "o "
        "descripción) o un número de documento concreto en las facturas y "
        "albaranes de proveedores. Para listar las facturas o compras "
        "generales "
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
    propFI["description"] = "Fecha de inicio opcional en formato 'yyyy-MM-dd'.";
    props["fecha_inicio"] = propFI;

    QJsonObject propFF;
    propFF["type"] = "string";
    propFF["description"] = "Fecha de fin opcional en formato 'yyyy-MM-dd'.";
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
    propFI["description"] = "Fecha de inicio opcional en formato 'yyyy-MM-dd'.";
    props["fecha_inicio"] = propFI;

    QJsonObject propFF;
    propFF["type"] = "string";
    propFF["description"] = "Fecha de fin opcional en formato 'yyyy-MM-dd'.";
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

  QNetworkReply *reply = m_netManager->post(request, jsonData);
  m_replyActual = reply;
  connect(reply, &QNetworkReply::finished, this, [this, reply]() {
    onChatReplyFinished(reply);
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
      const QString placeholder = QString("@@@LINK_PLACEHOLDER_%1@@@").arg(phIndex++);
      placeholders.append(QString("[%1](articulo://%2)").arg(nom, cod));
      textoConPlaceholders.replace(rxNom, placeholder);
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
  if (!reply)
    return;
  reply->deleteLater();
  // Si esta respuesta pertenece a una petición antigua o ya cancelada, ignorarla
  if (m_replyActual != reply) {
    return;
  }
  m_replyActual = nullptr;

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

  // Fallback inteligente: solo en profundidad 0 (cuando se enviaron tools)
  // para evitar bucles infinitos por falsos positivos en respuestas finales.
  if (toolCalls.isEmpty() && !content.isEmpty() && m_profundidadToolCalls == 0) {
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

  // Caso 1: La IA solicita ejecutar una o más herramientas (Tool Calls),
  // acotado a un máximo de profundidad para impedir bucles infinitos.
  constexpr int MAX_TOOL_DEPTH = 3;
  if (!toolCalls.isEmpty() && m_profundidadToolCalls < MAX_TOOL_DEPTH) {
    emit estadoCambiado("Consultando base de datos...");

    // Ejecutar hasta un máximo de 4 herramientas por turno para cubrir
    // las 4 tiendas físicas de la red sin descartar tiendas silenciosamente
    int ejecutadas = 0;
    QSet<QString> herramientasLlamadas;

    for (const QJsonValue &tcVal : toolCalls) {
      if (ejecutadas >= 4)
        break;
      QJsonObject tc = tcVal.toObject();
      QJsonObject func = tc.value("function").toObject();
      QString funcName = func.value("name").toString();
      QJsonValue argsVal = func.value("arguments");
      QJsonObject args;
      if (argsVal.isString()) {
        const QJsonDocument docArgs =
            QJsonDocument::fromJson(argsVal.toString().toUtf8());
        if (docArgs.isObject()) {
          args = docArgs.object();
        }
      } else {
        args = argsVal.toObject();
      }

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
            const double stockVal = a.contains("stock_total")
                                        ? a.value("stock_total").toDouble()
                                        : a.value("stock_actual").toDouble();
            const QString stockNum =
                (qAbs(stockVal - qRound64(stockVal)) < 0.001)
                    ? QString::number(qRound64(stockVal))
                    : QString::number(stockVal, 'f', 1);
            const QString desglose =
                a.value("stock_por_tienda").toString().trimmed();
            const QString stockCelda =
                desglose.isEmpty()
                    ? stockNum
                    : QString("%1 (%2)").arg(stockNum, desglose);

            md += QString("| `%1` | %2 | %3 | %4 | %5 | %6 |\n")
                      .arg(a.value("codigo").toString(),
                           a.value("nombre").toString(),
                           a.value("fabricante").toString(),
                           a.value("familia").toString(), stockCelda,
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
      nombreTool == "consultar_etiquetas_catalogo" ||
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
      nombreTool == "consultar_encargos" || nombreTool == "encargos_clientes" ||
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
  } else if (nombre == "consultar_etiquetas_catalogo") {
    return toolConsultarEtiquetasCatalogo(argumentos);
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
             nombre == "consultar_encargos" || nombre == "encargos_clientes" ||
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
QString limpiarTextoHtml(const QString &html, int maxLongitud) {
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
QStringList resolverConexiones(const QString &tiendaFiltro) {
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

static QList<AreaSaludNatural> g_cacheConocimiento;
static std::atomic<bool> g_conocimientoCargado{false};

/**
 * @brief Obtiene la base de conocimiento activa desde la base de datos (con
 * caché y fallback).
 */
QList<AreaSaludNatural> obtenerConocimientoFitoterapia() {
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

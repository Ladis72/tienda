#include "syncmanager.h"

#include "asistenteia.h"
#include "base_datos.h"
#include "configuracion.h"
#include "skip_sync_guard.h"
#include "unificarmaestros.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QNetworkInterface>
#include <QPointer>
#include <QSettings>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QSqlRecord>
#include <QTcpSocket>
#include <QTimeZone>
#include <QTimer>
#include <QMutex>
#include <QMutexLocker>
#include <QUuid>
#include <QtConcurrent>

extern Configuracion *conf;

// Helper para escapar literales de texto en SQL plano (protocolo texto
// requerido por el workaround de fechas de Qt 6 + MariaDB).
// Escapa primero '\\' y luego '\'' para evitar inyección SQL de 2.º orden.
static QString escaparSql(QString s) {
  s.replace("\\", "\\\\");
  s.replace("'", "''");
  return s;
}

// ─────────────────────────────────────────────────────────────────────────────
// Constantes
// ─────────────────────────────────────────────────────────────────────────────

/// Instancia singleton global
SyncManager *SyncManager::s_instance = nullptr;

static QMutex s_mutexParamsNube;
static SyncManager::ParamsConexionNube s_paramsNube;

SyncManager::ParamsConexionNube SyncManager::obtenerParamsNube() {
  QMutexLocker locker(&s_mutexParamsNube);
  return s_paramsNube;
}

/// Nombre de la conexión Qt para la BD en la nube (no "DB", que es la local)
const QString SyncManager::CONEXION_NUBE = "NUBE";

/// Tablas maestras cuyo contenido se comparte entre todas las tiendas.
const QStringList SyncManager::TABLAS_MAESTRAS = {
    "familias",  "fabricantes",    "proveedores",    "fpago",
    "impuestos", "formatos",       "motivosEntrada",
    "articulos", // depende de familias y fabricantes
    "articulo_packs", // depende de articulos
    "clientes",
    "codaux", // depende de articulos
    "tiendas",   "usuarios",       "permisos",
    "promociones", "promocion_articulos", "promocion_tiendas",
    "etiquetas_catalogo", "etiqueta_alias", "articulo_etiquetas",
    "vales", // vales de fidelidad (estado se propaga via nube)
    "ia_config", "ia_conocimiento"};

/// Tablas transaccionales locales que se consolidan en la nube (tickets,
/// pedidos, arqueos, etc.)
const QStringList SyncManager::TABLAS_TRANSACCIONALES = {
    "tickets",        "ticketss",        "lineasticket", "arqueos",
    "pedidos",        "lineaspedido",    "facturas",     "albaranes",
    "salidaGenero",   "entradasSalidas", "lotes",        "ia_logs_peticiones",
    "historico_stock"};

const QMap<QString, QStringList> SyncManager::CAMPOS_EXCLUIDOS = {
    {"articulos",
     {"stock", "min", "max", "pendientes_pedido", "ultima_venta",
      "ultimo_pedido", "encargados", "minimo_pedido"}},
    {"permisos", {"id"}},
    {"vales", {"idvales"}},
    {"codaux", {"id"}}, // id es AUTO_INCREMENT local; sincronizamos por clave
                        // natural 'aux'
    {"ia_config", {"url_servidor"}}};

// ─────────────────────────────────────────────────────────────────────────────
// Constructor / Destructor
// ─────────────────────────────────────────────────────────────────────────────

SyncManager::SyncManager(QObject *parent)
    : QObject(parent), m_timerPing(new QTimer(this)),
      m_timerSync(new QTimer(this)), m_hayConexion(false),
      m_syncActivo(false), m_idTiendaLocal(0) {
  s_instance = this;

  // Comprobación de conexión cada 30 segundos
  m_timerPing->setInterval(2 * 60 * 1000);
  connect(m_timerPing, &QTimer::timeout, this, &SyncManager::comprobarConexion);

  // Sincronización cada 5 minutos
  m_timerSync->setInterval(5 * 60 * 1000);
  connect(m_timerSync, &QTimer::timeout, this, &SyncManager::sincronizar);

  // Intentar cargar el ID de la tienda local al inicio
  cargarIdTiendaLocal();
}

SyncManager::~SyncManager() {
  if (m_timerPing)
    m_timerPing->stop();
  if (m_timerSync)
    m_timerSync->stop();
  // Esperar a que termine cualquier ciclo de sincronización en segundo plano
  // antes de destruir miembros o cerrar conexiones (evita use-after-free).
  if (m_futuroSync.isRunning()) {
    m_futuroSync.waitForFinished();
  }
  if (s_instance == this) {
    s_instance = nullptr;
  }
  desconectarNube();
}

void SyncManager::iniciar() {
  const bool esPrincipal = (!conf || conf->esPuestoPrincipal());
  if (esPrincipal) {
    crearTablasSyncLocal();
    crearTriggers();
    m_timerPing->start();
    m_timerSync->start();
    comprobarConexion();
    qDebug() << "SyncManager: iniciado en modo Puesto Principal "
                "(sincronización activa)";
  } else {
    // En TPVs secundarios de la misma tienda o sesiones remotas, solo
    // mantenemos abierta la conexión NUBE para consultas analíticas/IA; el
    // puesto principal es el único que ejecuta triggers y el ciclo de
    // sync_cola.
    m_timerPing->start();
    comprobarConexion();
    qDebug() << "SyncManager: iniciado en modo Puesto Secundario / Remoto "
                "(solo lectura de Nube)";
  }
}

void SyncManager::crearTablasSyncLocal() {
  QSqlDatabase db = QSqlDatabase::database(conf->getConexionLocal());
  QSqlQuery q(db);

  // Asegurar existencia y columnas de las tablas del subsistema IA en local
  baseDatos::crearTablasIA(db);
  // Asegurar columnas de tienda online en articulos y familias (local)
  baseDatos::asegurarColumnasOnlineArticulos(db);
  baseDatos::asegurarColumnasOnlineFamilias(db);
  // Asegurar tablas del sistema de etiquetas de catálogo (local)
  baseDatos::asegurarTablasEtiquetasCatalogo(db);
  // Asegurar esquema ampliado y columnas de tienda online en clientes (local)
  baseDatos::asegurarColumnasOnlineClientes(db);
  // Asegurar tabla de pedidos online importados (local)
  baseDatos::asegurarTablaPedidosWoo(db);
  // Migrar de forma segura e idempotente tipos de datos (DECIMAL), longitudes y PK/índices duplicados
  baseDatos::asegurarTiposDatosYLongitudes(db);

  q.exec("CREATE TABLE IF NOT EXISTS sync_cola ("
         "  id          BIGINT UNSIGNED AUTO_INCREMENT PRIMARY KEY,"
         "  tabla       VARCHAR(64)  NOT NULL,"
         "  id_registro VARCHAR(64)  NOT NULL,"
         "  accion      ENUM('INSERT','UPDATE','DELETE') NOT NULL,"
         "  fecha       DATETIME     NOT NULL DEFAULT CURRENT_TIMESTAMP,"
         "  subido      TINYINT(1)   NOT NULL DEFAULT 0"
         ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4");

  // Índice para la purga periódica de registros ya subidos (subido=1, fecha
  // antigua). Comprobar por nombre de índice exacto para evitar duplicados.
  q.exec(
      "SELECT COUNT(*) FROM information_schema.statistics "
      "WHERE table_schema = (SELECT DATABASE()) AND table_name = 'sync_cola' "
      "AND index_name = 'idx_sync_cola_purga'");
  if (q.next() && q.value(0).toInt() == 0) {
    q.exec(
        "ALTER TABLE sync_cola ADD INDEX idx_sync_cola_purga (subido, fecha)");
  }

  q.exec("CREATE TABLE IF NOT EXISTS sync_control ("
         "  tabla       VARCHAR(64) PRIMARY KEY,"
         "  ultima_sync DATETIME    NOT NULL DEFAULT '2000-01-01 00:00:00'"
         ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4");

  // Watermark para controlar cuándo se hizo la última purga (máx. una vez al
  // día) y si ya se realizó el volcado inicial de lotes
  q.prepare(
      "INSERT IGNORE INTO sync_control (tabla) VALUES ('sync_cola_purga')");
  q.exec();
  q.prepare("INSERT IGNORE INTO sync_control (tabla) VALUES ('lotes_inicial')");
  q.exec();

  // Índices críticos para rendimiento en TPV, facturación y compras
  q.exec("ALTER TABLE `lineasticket_tmp` ADD INDEX IF NOT EXISTS `idx_orden` "
         "(`orden`)");
  q.exec("ALTER TABLE `facturas` ADD INDEX IF NOT EXISTS `idx_nfactura` "
         "(`nFactura`)");
  q.exec("ALTER TABLE `lineaspedido` ADD INDEX IF NOT EXISTS `idx_cod_doc` "
         "(`cod`, `nDocumento`)");

  for (const QString &tabla : TABLAS_MAESTRAS) {
    q.exec(QString("ALTER TABLE `%1` ADD COLUMN IF NOT EXISTS id_tienda_origen "
                   "INT DEFAULT NULL")
               .arg(tabla));
    q.exec(QString("ALTER TABLE `%1` ADD COLUMN IF NOT EXISTS updated_at "
                   "TIMESTAMP DEFAULT CURRENT_TIMESTAMP "
                   "ON UPDATE CURRENT_TIMESTAMP")
               .arg(tabla));

    // Comprobar por nombre de índice exacto para evitar duplicados.
    // Buscar por index_name (no por column_name) para no confundirse con
    // otros índices que usen la misma columna (p.ej. PRIMARY, UNIQUE).
    QString checkIdx =
        QString(
            "SELECT COUNT(*) FROM information_schema.statistics "
            "WHERE table_schema = (SELECT DATABASE()) AND table_name = '%1' "
            "AND index_name = 'idx_%1_updated'")
            .arg(tabla);
    if (q.exec(checkIdx) && q.next() && q.value(0).toInt() == 0) {
      q.exec(QString("ALTER TABLE `%1` ADD INDEX idx_%1_updated (updated_at)")
                 .arg(tabla));
    }

    q.prepare("INSERT IGNORE INTO sync_control (tabla) VALUES (?)");
    q.addBindValue(tabla);
    q.exec();
  }

  // ── Migración: vale_uuid como identificador global único para vales ──────
  // Evita colisiones de idvales AUTO_INCREMENT entre tiendas al sincronizar.
  q.exec("ALTER TABLE `vales` ADD COLUMN IF NOT EXISTS "
         "vale_uuid CHAR(36) NOT NULL DEFAULT ''");
  // Rellenar UUID en los vales existentes que lo tengan vacío
  q.exec("UPDATE vales SET vale_uuid = UUID() WHERE vale_uuid = '' OR "
         "vale_uuid IS NULL");
  // Índice único para garantizar unicidad en la nube
  q.exec("SELECT COUNT(*) FROM information_schema.statistics "
         "WHERE table_schema = DATABASE() AND table_name = 'vales' "
         "AND index_name = 'uq_vale_uuid'");
  if (q.next() && q.value(0).toInt() == 0) {
    q.exec("ALTER TABLE vales ADD UNIQUE INDEX uq_vale_uuid (vale_uuid)");
  }

  // ── Migración: clave natural 'aux' en codaux para evitar colisiones de id ──
  // Permite acumular múltiples códigos auxiliares del mismo artículo desde
  // cualquier tienda.
  {
    SkipSyncGuard guard(conf->getConexionLocal());
    q.exec("ALTER TABLE `codaux` MODIFY COLUMN `id` INT(11) NOT NULL "
           "AUTO_INCREMENT");
    q.exec("UPDATE `codaux` SET `cod` = TRIM(`cod`), `aux` = TRIM(`aux`) "
           "WHERE `cod` != TRIM(`cod`) OR `aux` != TRIM(`aux`)");
    // Eliminar duplicados previos de 'aux' conservando el registro más reciente
    q.exec("DELETE c1 FROM `codaux` c1 "
           "INNER JOIN `codaux` c2 ON c1.`aux` = c2.`aux` "
           "AND (COALESCE(c1.`updated_at`, '1970-01-01 00:00:00') < "
           "COALESCE(c2.`updated_at`, '1970-01-01 00:00:00') "
           "OR (COALESCE(c1.`updated_at`, '1970-01-01 00:00:00') = "
           "COALESCE(c2.`updated_at`, '1970-01-01 00:00:00') "
           "AND c1.`id` < c2.`id`))");
  }
  // Índice único global sobre 'aux' (requisito para ON DUPLICATE KEY UPDATE sin
  // 'id')
  q.exec("SELECT COUNT(*) FROM information_schema.statistics "
         "WHERE table_schema = DATABASE() AND table_name = 'codaux' "
         "AND index_name = 'uq_codaux_aux'");
  if (q.next() && q.value(0).toInt() == 0) {
    q.exec("ALTER TABLE `codaux` ADD UNIQUE INDEX `uq_codaux_aux` (`aux`)");
  }
  // Índice sobre 'cod' para acelerar consultas de todos los auxiliares de un
  // artículo
  q.exec("SELECT COUNT(*) FROM information_schema.statistics "
         "WHERE table_schema = DATABASE() AND table_name = 'codaux' "
         "AND index_name = 'idx_codaux_cod'");
  if (q.next() && q.value(0).toInt() == 0) {
    q.exec("ALTER TABLE `codaux` ADD INDEX `idx_codaux_cod` (`cod`)");
  }

  q.prepare(
      "INSERT IGNORE INTO sync_control (tabla) VALUES ('sync_unificaciones')");
  q.exec();

  q.exec("CREATE TABLE IF NOT EXISTS sync_unificaciones ("
         "  id          BIGINT UNSIGNED AUTO_INCREMENT PRIMARY KEY,"
         "  tabla       VARCHAR(64)  NOT NULL,"
         "  id_perdedor VARCHAR(64)  NOT NULL,"
         "  id_ganador  VARCHAR(64)  NOT NULL,"
         "  subido      TINYINT(1)   NOT NULL DEFAULT 0,"
         "  fecha       DATETIME     NOT NULL DEFAULT CURRENT_TIMESTAMP"
         ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4");

  // Índice único para que la subida de unificaciones sea idempotente (ON
  // DUPLICATE KEY)
  q.exec("ALTER TABLE sync_unificaciones ADD UNIQUE INDEX IF NOT EXISTS "
         "uq_unif (tabla, id_perdedor)");

  // Tabla de tombstones: registra qué filas se han borrado en la nube para
  // poder propagar el borrado a las demás tiendas (el download no ve filas
  // borradas).
  q.exec("CREATE TABLE IF NOT EXISTS sync_borrados ("
         "  id          BIGINT UNSIGNED AUTO_INCREMENT PRIMARY KEY,"
         "  tabla       VARCHAR(64)  NOT NULL,"
         "  id_registro VARCHAR(64)  NOT NULL,"
         "  fecha       DATETIME     NOT NULL DEFAULT CURRENT_TIMESTAMP,"
         "  UNIQUE KEY uq_borrado (tabla, id_registro)"
         ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4");

  q.prepare("INSERT IGNORE INTO sync_control (tabla) VALUES ('sync_borrados')");
  q.exec();

  // Watermark para la bajada de cambios de pago (pagada) desde facturas_nube
  q.prepare(
      "INSERT IGNORE INTO sync_control (tabla) VALUES ('facturas_nube_pagos')");
  q.exec();
}

void SyncManager::crearTriggers() {
  for (const QString &tabla : TABLAS_MAESTRAS) {
    QString pk = getPkTabla(tabla);
    if (pk.isEmpty())
      continue;
    crearTrigger(tabla, pk, "INSERT");
    crearTrigger(tabla, pk, "UPDATE");
    crearTrigger(tabla, pk, "DELETE");
  }

  for (const QString &tabla : TABLAS_TRANSACCIONALES) {
    QString pk = getPkTabla(tabla);
    if (pk.isEmpty())
      continue;
    crearTrigger(tabla, pk, "INSERT");
    crearTrigger(tabla, pk, "UPDATE");
    crearTrigger(tabla, pk, "DELETE");
  }

  // Limpieza: eliminar triggers de tablas que ya no se sincronizan (como
  // 'directorios')
  QSqlQuery q(QSqlDatabase::database(conf->getConexionLocal()));
  q.exec("DROP TRIGGER IF EXISTS sync_directorios_insert");
  q.exec("DROP TRIGGER IF EXISTS sync_directorios_update");
  q.exec("DROP TRIGGER IF EXISTS sync_directorios_delete");

  // Trigger BEFORE INSERT en 'vales' para garantizar que NEW.vale_uuid tenga un
  // UUID válido antes de que se dispare sync_vales_insert (incluso si el INSERT
  // no especificó vale_uuid)
  q.exec("DROP TRIGGER IF EXISTS sync_vales_before_insert");
  q.exec("CREATE TRIGGER sync_vales_before_insert BEFORE INSERT ON vales FOR "
         "EACH ROW BEGIN "
         "  IF NEW.vale_uuid IS NULL OR NEW.vale_uuid = '' THEN "
         "    SET NEW.vale_uuid = UUID(); "
         "  END IF; "
         "END");
}

void SyncManager::crearTrigger(const QString &nombreTabla,
                               const QString &clavePrimaria,
                               const QString &evento) {
  QSqlDatabase db = QSqlDatabase::database(conf->getConexionLocal());
  QSqlQuery q(db);
  QString nombreTrigger =
      QString("sync_%1_%2").arg(nombreTabla).arg(evento.toLower());
  q.exec(QString("DROP TRIGGER IF EXISTS %1").arg(nombreTrigger));

  QString prefijo = (evento == "DELETE") ? "OLD" : "NEW";
  // Para 'permisos', la clave natural compartida entre tiendas es (rol, clave)
  // en lugar del id AUTO_INCREMENT local
  QString exprId = (nombreTabla == "permisos")
                       ? QString("CONCAT(%1.rol, ':', %1.clave)").arg(prefijo)
                       : QString("%1.%2").arg(prefijo, clavePrimaria);
  QString sql =
      QString("CREATE TRIGGER %1 AFTER %2 ON %3 FOR EACH ROW BEGIN "
              "  IF @skip_sync IS NULL OR @skip_sync = 0 THEN "
              "    INSERT INTO sync_cola (tabla, id_registro, accion) VALUES "
              "('%3', %4, '%2'); "
              "  END IF; "
              "END")
          .arg(nombreTrigger, evento, nombreTabla, exprId);
  if (!q.exec(sql)) {
    qDebug() << "SyncManager: Error creando trigger" << nombreTrigger << ":"
             << q.lastError().text();
  }
}

bool SyncManager::conectarNube() {
  if (QSqlDatabase::contains(CONEXION_NUBE) &&
      QSqlDatabase::database(CONEXION_NUBE).isOpen())
    return true;

  QSqlQuery q(QSqlDatabase::database(conf->getConexionLocal()));
  q.exec("SELECT servidor, puerto, baseDatos, usuario, clave, ssl_ca FROM "
         "config_nube WHERE id = 1");
  if (!q.first())
    return false;

  QString host = q.value(0).toString().trimmed();
  int port = q.value(1).toInt() > 0 ? q.value(1).toInt() : 3306;

  // Fallback dinámico: si el host configurado en config_nube no responde,
  // probar el respaldo definido en [Nube]/host de tienda.ini (sin redirigir a
  // IPs de tiendas).
  QTcpSocket sockTest;
  sockTest.connectToHost(host, port);
  bool socketOk = sockTest.waitForConnected(1500);
  if (!socketOk) {
    // Abortar explícitamente el socket antes de reintentar para que Qt no
    // ignore el segundo connectToHost() si el primer intento quedó en
    // ConnectingState/HostLookupState.
    sockTest.abort();
    QSettings s(Configuracion::rutaIniLectura("Nube/host"),
                QSettings::IniFormat);
    QString ipFallback = s.value("Nube/host", "").toString().trimmed();
    if (!ipFallback.isEmpty() && ipFallback != host) {
      sockTest.connectToHost(ipFallback, port);
      if (sockTest.waitForConnected(1500)) {
        host = ipFallback;
        socketOk = true;
      }
    }
  }
  sockTest.disconnectFromHost();

  if (!socketOk) {
    // Si ningún host responde en el puerto 3306, abortar inmediatamente sin
    // llamar a dbNube.open() para evitar congelaciones de interfaz por timeout
    // del driver MySQL
    return false;
  }

  QSqlDatabase dbNube;
  if (QSqlDatabase::contains(CONEXION_NUBE)) {
    dbNube = QSqlDatabase::database(CONEXION_NUBE);
  } else {
    dbNube = QSqlDatabase::addDatabase("QMYSQL", CONEXION_NUBE);
  }

  dbNube.setHostName(host);
  dbNube.setPort(port);
  dbNube.setDatabaseName(q.value(2).toString());
  dbNube.setUserName(q.value(3).toString());
  dbNube.setPassword(q.value(4).toString());

  QString sslCa = q.value(5).toString();
  if (!sslCa.isEmpty()) {
    if (QDir::isRelativePath(sslCa))
      sslCa = QCoreApplication::applicationDirPath() + "/" + sslCa;
    dbNube.setConnectOptions(
        "SSL_CA=" + sslCa +
        ";MYSQL_OPT_CONNECT_TIMEOUT=4;MYSQL_OPT_READ_"
        "TIMEOUT=30;MYSQL_OPT_WRITE_TIMEOUT=30;MYSQL_OPT_RECONNECT=1");
  } else {
    dbNube.setConnectOptions(
        "MYSQL_OPT_CONNECT_TIMEOUT=4;MYSQL_OPT_READ_"
        "TIMEOUT=30;MYSQL_OPT_WRITE_TIMEOUT=30;MYSQL_OPT_RECONNECT=1");
  }

  if (!dbNube.open()) {
    qDebug() << "SyncManager: No se pudo abrir conexión con" << host << ":"
             << dbNube.lastError().text();
    return false;
  }

  // Guardar una copia thread-safe de los parámetros para hilos secundarios (sin clonar QSqlDatabase)
  {
    QMutexLocker locker(&s_mutexParamsNube);
    s_paramsNube.host = dbNube.hostName();
    s_paramsNube.port = dbNube.port();
    s_paramsNube.dbName = dbNube.databaseName();
    s_paramsNube.user = dbNube.userName();
    s_paramsNube.pass = dbNube.password();
    s_paramsNube.connectOptions = dbNube.connectOptions();
    s_paramsNube.valido = true;
  }

  // Forzar zona horaria UTC para que los updated_at sean universales
  QSqlQuery qTZ(dbNube);
  qTZ.exec("SET time_zone = '+00:00'");

  // Verificar conexión real
  qTZ.exec("SELECT DATABASE()");
  if (qTZ.next()) {
    qDebug() << "SyncManager: Conectado con éxito a" << dbNube.hostName()
             << "Base de Datos:" << qTZ.value(0).toString();
  }

  // Asegurar que las tablas de la nube estén inicializadas (solo desde el
  // puesto principal)
  if (!conf || conf->esPuestoPrincipal()) {
    baseDatos::inicializarEsquemaNube();
  }

  // Marcar flag de conexión activa para evitar desconexiones periódicas por
  // heartbeat
  m_hayConexion = true;

  return true;
}

void SyncManager::desconectarNube() {
  if (QSqlDatabase::contains(CONEXION_NUBE)) {
    // Cerrar la conexión sin destruirla con removeDatabase para evitar
    // invalidar punteros de QSqlQueryModel/QTableView activos que provocarían
    // SIGSEGV en mysql_stmt_fetch
    QSqlDatabase::database(CONEXION_NUBE).close();
  }
  m_hayConexion = false;
}

void SyncManager::comprobarConexion() {
  bool anterior = m_hayConexion;
  const bool esPrincipal = (!conf || conf->esPuestoPrincipal());

  QSqlQuery q(QSqlDatabase::database(conf->getConexionLocal()));
  q.exec("SELECT servidor, puerto FROM config_nube WHERE id = 1");
  if (!q.first()) {
    if (anterior)
      emit conexionPerdida();
    desconectarNube();
    return;
  }

  QString host = q.value(0).toString().trimmed();
  int port = q.value(1).toInt() > 0 ? q.value(1).toInt() : 3306;

  if (!anterior) {
    // Solo hacemos el ping TCP si no estamos conectados, para evitar bloqueos
    // largos de la UI si la BD está apagada.
    QTcpSocket socket;
    socket.connectToHost(host, port);
    bool ok = socket.waitForConnected(1500);
    if (!ok) {
      // Abortar el intento anterior para permitir reconectar sobre el mismo
      // socket
      socket.abort();
      // Fallback dinámico únicamente al respaldo [Nube]/host de tienda.ini
      QSettings s(Configuracion::rutaIniLectura("Nube/host"),
                  QSettings::IniFormat);
      QString ipFallback = s.value("Nube/host", "").toString().trimmed();
      if (!ipFallback.isEmpty() && ipFallback != host) {
        socket.connectToHost(ipFallback, port);
        ok = socket.waitForConnected(1500);
      }
    }
    if (!ok) {
      // Sigue sin haber conexión o el puerto está cerrado, no bloqueamos la UI
      m_hayConexion = false;
      return;
    }
    socket.disconnectFromHost();

    desconectarNube();
    if (conectarNube()) {
      m_hayConexion = true;
      if (esPrincipal) {
        prepararTablasRemotas();
      }
      emit conexionRecuperada();
      // Ejecutamos la primera sincronizacion despues de recuperar solo en el
      // puesto principal
      if (esPrincipal) {
        sincronizar();
      }
    } else {
      m_hayConexion = false;
    }
  } else {
    // Ya estabamos conectados; hacer ping rápido a la BD a través de la
    // conexión existente.
    QSqlDatabase dbNube = QSqlDatabase::database(CONEXION_NUBE);
    if (dbNube.isOpen()) {
      QSqlQuery qPing(dbNube);
      if (!qPing.exec("SELECT 1")) {
        desconectarNube();
        if (!conectarNube()) {
          m_hayConexion = false;
          emit conexionPerdida();
        } else {
          m_hayConexion = true;
          if (esPrincipal) {
            prepararTablasRemotas();
          }
        }
      } else {
        m_hayConexion = true;
      }
    } else {
      if (!conectarNube()) {
        m_hayConexion = false;
        emit conexionPerdida();
      } else {
        m_hayConexion = true;
        if (esPrincipal) {
          prepararTablasRemotas();
        }
      }
    }
  }
}

void SyncManager::sincronizar() {
  if (conf && !conf->esPuestoPrincipal()) {
    qDebug() << "SyncManager: Puesto secundario/remoto — la sincronización de "
                "cola la realiza el puesto principal";
    return;
  }
  if (m_syncActivo.exchange(true)) {
    qDebug() << "SyncManager: Sincronización ya en curso, se omite este ciclo";
    return;
  }

  if (!m_hayConexion && !conectarNube()) {
    m_syncActivo = false;
    qDebug()
        << "SyncManager: Sincronización cancelada (sin conexión a la nube)";
    return;
  }

  qDebug() << "SyncManager: Iniciando ciclo de sincronización..."
           << QDateTime::currentDateTime().toString("HH:mm:ss");

  // Capturar los parámetros de la conexión local y de la nube en el hilo GUI.
  // QSqlDatabase no se puede compartir entre hilos, así que el hilo del pool
  // abrirá sus propias conexiones clonadas con estos parámetros.
  QSqlDatabase dbLocalGui = QSqlDatabase::database(conf->getConexionLocal());
  const QString driverLocal = dbLocalGui.driverName();
  const QString hostLocal = dbLocalGui.hostName();
  const int portLocal = dbLocalGui.port();
  const QString baseLocal = dbLocalGui.databaseName();
  const QString userLocal = dbLocalGui.userName();
  const QString passLocal = dbLocalGui.password();

  QSqlDatabase dbNubeGui = QSqlDatabase::database(CONEXION_NUBE);
  const QString hostNube = dbNubeGui.hostName();
  const int portNube = dbNubeGui.port();
  const QString baseNube = dbNubeGui.databaseName();
  const QString userNube = dbNubeGui.userName();
  const QString passNube = dbNubeGui.password();
  const QString optsNube = dbNubeGui.connectOptions();

  const QString usuario = conf->getUsuario(); // capturado en el hilo GUI
                                              // (seguro para el hilo de pool)
  QPointer<SyncManager> self = this;

  m_futuroSync = QtConcurrent::run([=]() {
    if (!self)
      return;

    QString connLocalClone =
        "SyncLocal_" + QUuid::createUuid().toString(QUuid::WithoutBraces);
    QString connNubeClone =
        "SyncNube_" + QUuid::createUuid().toString(QUuid::WithoutBraces);

    int subidos = 0, subUnif = 0, bajados = 0;
    bool okNube = false;
    {
      QSqlDatabase dbLocal =
          QSqlDatabase::addDatabase(driverLocal, connLocalClone);
      dbLocal.setHostName(hostLocal);
      if (portLocal > 0)
        dbLocal.setPort(portLocal);
      dbLocal.setDatabaseName(baseLocal);
      dbLocal.setUserName(userLocal);
      dbLocal.setPassword(passLocal);
      bool okLocal = dbLocal.open();
      bool lockAdquirido = false;

      if (okLocal) {
        // Forzar zona horaria UTC en la sesión clonada local para coherencia de
        // marcas de tiempo (updated_at y UNIX_TIMESTAMP) con la nube.
        QSqlQuery qTzLocal(dbLocal);
        qTzLocal.exec("SET time_zone = '+00:00'");

        // Adquirir bloqueo consultivo no bloqueante en MariaDB local para
        // impedir que dos instancias/terminales ejecuten SyncManager a la vez.
        if (qTzLocal.exec("SELECT GET_LOCK('tienda_sync_lock', 0)") &&
            qTzLocal.next() && qTzLocal.value(0).toInt() == 1) {
          lockAdquirido = true;
        } else {
          qDebug() << "SyncManager: Otro puesto está ejecutando la "
                      "sincronización en esta BD local, se omite este ciclo.";
        }
      }

      QSqlDatabase dbNube;
      if (okLocal && lockAdquirido) {
        dbNube = QSqlDatabase::addDatabase("QMYSQL", connNubeClone);
        dbNube.setHostName(hostNube);
        if (portNube > 0)
          dbNube.setPort(portNube);
        dbNube.setDatabaseName(baseNube);
        dbNube.setUserName(userNube);
        dbNube.setPassword(passNube);
        if (!optsNube.isEmpty())
          dbNube.setConnectOptions(optsNube);
        okNube = dbNube.open();
        if (okNube) {
          // Forzar zona horaria UTC en la conexión clonada de la nube
          QSqlQuery qTzNube(dbNube);
          qTzNube.exec("SET time_zone = '+00:00'");
        }
      }

      if (okLocal && lockAdquirido && okNube) {
        subidos = self->subirCambios(connLocalClone, connNubeClone, usuario);
        subUnif =
            self->subirUnificaciones(connLocalClone, connNubeClone, usuario);
        self->sincronizarLotesInicial(connLocalClone, connNubeClone, usuario);
        bajados = self->bajarCambios(connLocalClone, connNubeClone, usuario);
        qDebug() << "SyncManager: Ciclo completado — Registros subidos:"
                 << subidos << "| Unificaciones subidas:" << subUnif
                 << "| Registros bajados:" << bajados;
      } else if (!lockAdquirido) {
        okNube = true; // No marcar caída de conexión si solo se cedió el turno
      } else {
        qWarning() << "SyncManager: No se pudieron abrir las conexiones del "
                      "ciclo de sync"
                   << "(local:" << okLocal << ", nube:" << okNube << ")";
      }

      // Purga periódica de sync_cola (máx. una vez al día) usando la conexión
      // local clonada
      if (okLocal && lockAdquirido)
        self->purgarCola(connLocalClone, usuario);

      if (okLocal && lockAdquirido) {
        QSqlQuery qUnlock(dbLocal);
        qUnlock.exec("SELECT RELEASE_LOCK('tienda_sync_lock')");
      }

      if (dbNube.isOpen())
        dbNube.close();
      if (dbLocal.isOpen())
        dbLocal.close();
    }

    if (QSqlDatabase::contains(connNubeClone))
      QSqlDatabase::removeDatabase(connNubeClone);
    if (QSqlDatabase::contains(connLocalClone))
      QSqlDatabase::removeDatabase(connLocalClone);

    // Volver al hilo GUI para actualizar estado y emitir la señal
    QMetaObject::invokeMethod(
        self,
        [self, subidos, bajados, okNube]() {
          if (!self)
            return;
          self->m_syncActivo = false;
          if (!okNube && self->m_hayConexion) {
            self->m_hayConexion = false;
            emit self->conexionPerdida();
          }
          emit self->syncCompletado(subidos, bajados);
        },
        Qt::QueuedConnection);
  });
}

int SyncManager::subirCambios(const QString &connLocal, const QString &connNube,
                              const QString &usuario) {
  cargarIdTiendaLocal(connLocal);
  QSqlDatabase dbLocal = QSqlDatabase::database(connLocal);
  QSqlDatabase dbNube = QSqlDatabase::database(connNube);
  QSqlQuery cola(dbLocal);
  // Paginar en lotes de 500 para acotar memoria, tiempo por ciclo y tamaño SQL
  cola.exec("SELECT id, tabla, id_registro, accion FROM sync_cola WHERE subido "
            "= 0 ORDER BY fecha ASC LIMIT 500");

  int subidos = 0;
  int erroresConsecutivos = 0;
  QList<qint64> procesados;
  while (cola.next()) {
    qint64 idCola = cola.value(0).toLongLong();
    QString tabla = cola.value(1).toString();
    QString idReg = cola.value(2).toString();
    QString accion = cola.value(3).toString();
    bool ok = false;

    if (TABLAS_TRANSACCIONALES.contains(tabla)) {
      // Evitar subir registros transaccionales con id_tienda = 0 si no se pudo
      // resolver la tienda local
      if (m_idTiendaLocal <= 0) {
        cargarIdTiendaLocal(connLocal);
        if (m_idTiendaLocal <= 0) {
          qWarning() << "SyncManager: omitiendo subida de" << tabla
                     << "porque m_idTiendaLocal es 0";
          continue;
        }
      }
      if (accion == "DELETE") {
        QSqlQuery del(dbNube);
        if (tabla == "tickets") {
          del.prepare("DELETE FROM `tickets_nube` WHERE `id_tienda` = ? AND "
                      "`ticket` = ?");
          del.addBindValue(m_idTiendaLocal.load());
          del.addBindValue(idReg);
        } else if (tabla == "ticketss") {
          del.prepare("DELETE FROM `ticketss_nube` WHERE `id_tienda` = ? AND "
                      "`ticket` = ?");
          del.addBindValue(m_idTiendaLocal.load());
          del.addBindValue(idReg);
        } else if (tabla == "lineasticket") {
          del.prepare("DELETE FROM `lineasticket_nube` WHERE `id_tienda` = ? "
                      "AND `id_local` = ?");
          del.addBindValue(m_idTiendaLocal.load());
          del.addBindValue(idReg);
        } else if (tabla == "arqueos") {
          del.prepare("DELETE FROM `arqueos_nube` WHERE `id_tienda` = ? AND "
                      "`id_local` = ?");
          del.addBindValue(m_idTiendaLocal.load());
          del.addBindValue(idReg);
        } else if (tabla == "pedidos") {
          del.prepare("DELETE FROM `pedidos_nube` WHERE `id_tienda` = ? AND "
                      "`id_local` = ?");
          del.addBindValue(m_idTiendaLocal.load());
          del.addBindValue(idReg);
        } else if (tabla == "lineaspedido") {
          del.prepare("DELETE FROM `lineaspedido_nube` WHERE `id_tienda` = ? "
                      "AND `id_local` = ?");
          del.addBindValue(m_idTiendaLocal.load());
          del.addBindValue(idReg);
        } else if (tabla == "facturas") {
          del.prepare("DELETE FROM `facturas_nube` WHERE `id_tienda` = ? "
                      "AND `id_local` = ?");
          del.addBindValue(m_idTiendaLocal.load());
          del.addBindValue(idReg);
        } else if (tabla == "albaranes") {
          del.prepare("DELETE FROM `albaranes_nube` WHERE `id_tienda` = ? "
                      "AND `id_local` = ?");
          del.addBindValue(m_idTiendaLocal.load());
          del.addBindValue(idReg);
        } else if (tabla == "salidaGenero") {
          del.prepare("DELETE FROM `salidas_nube` WHERE `id_tienda_origen` = ? "
                      "AND `id_local` = ?");
          del.addBindValue(m_idTiendaLocal.load());
          del.addBindValue(idReg);
        } else if (tabla == "entradasSalidas") {
          del.prepare("DELETE FROM `entradasalida_nube` WHERE `id_tienda` = ? "
                      "AND `id_local` = ?");
          del.addBindValue(m_idTiendaLocal.load());
          del.addBindValue(idReg);
        } else if (tabla == "lotes") {
          del.prepare("DELETE FROM `stock_tiendas_nube` WHERE `id_tienda` = ? "
                      "AND `id_local` = ?");
          del.addBindValue(m_idTiendaLocal.load());
          del.addBindValue(idReg);
        } else if (tabla == "ia_logs_peticiones") {
          del.prepare("DELETE FROM `ia_logs_peticiones` WHERE `id_tienda` = ? "
                      "AND `id_local` = ?");
          del.addBindValue(m_idTiendaLocal.load());
          del.addBindValue(idReg);
        } else if (tabla == "historico_stock") {
          del.prepare(
              "DELETE FROM `historico_stock_nube` WHERE `id_tienda` = ? "
              "AND `id_local` = ?");
          del.addBindValue(m_idTiendaLocal.load());
          del.addBindValue(idReg);
        }
        ok = del.exec();
      } else {
        QString pk = getPkTabla(tabla);
        QSqlQuery reg(dbLocal);
        QString sqlReg = QString("SELECT * FROM `%1` WHERE `%2` = '%3'")
                             .arg(tabla, pk, escaparSql(idReg));
        bool regExecOk = reg.exec(sqlReg);
        if (regExecOk && reg.first()) {
          QSqlRecord rec = reg.record();
          QSqlQuery ins(dbNube);
          if (tabla == "tickets") {
            ins.prepare(
                "INSERT INTO `tickets_nube` (id_tienda, ticket, usuario, "
                "cliente, fecha, hora, base, iva, descuento, total, fpago, "
                "cobrado, entrega, cambio) "
                "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
                "ON DUPLICATE KEY UPDATE usuario=VALUES(usuario), "
                "cliente=VALUES(cliente), fecha=VALUES(fecha), "
                "hora=VALUES(hora), base=VALUES(base), iva=VALUES(iva), "
                "descuento=VALUES(descuento), total=VALUES(total), "
                "fpago=VALUES(fpago), cobrado=VALUES(cobrado), "
                "entrega=VALUES(entrega), cambio=VALUES(cambio)");
            ins.addBindValue(m_idTiendaLocal.load());
            ins.addBindValue(rec.value("ticket"));
            ins.addBindValue(
                rec.value("usuario").toInt() > 0 ? rec.value("usuario") : 1);
            ins.addBindValue(
                rec.value("cliente").toInt() > 0 ? rec.value("cliente") : 1);
            ins.addBindValue(rec.value("fecha"));
            ins.addBindValue(rec.value("hora"));
            ins.addBindValue(rec.value("base"));
            ins.addBindValue(rec.value("iva"));
            ins.addBindValue(rec.value("descuento"));
            ins.addBindValue(rec.value("total"));
            ins.addBindValue(rec.value("fpago"));
            ins.addBindValue(rec.value("cobrado"));
            ins.addBindValue(rec.value("entrega"));
            ins.addBindValue(rec.value("cambio"));
            ok = ins.exec();
          } else if (tabla == "ticketss") {
            ins.prepare(
                "INSERT INTO `ticketss_nube` (id_tienda, ticket, usuario, "
                "cliente, fecha, hora, base, iva, descuento, total, fpago, "
                "cobrado, entrega, cambio) "
                "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
                "ON DUPLICATE KEY UPDATE usuario=VALUES(usuario), "
                "cliente=VALUES(cliente), fecha=VALUES(fecha), "
                "hora=VALUES(hora), base=VALUES(base), iva=VALUES(iva), "
                "descuento=VALUES(descuento), total=VALUES(total), "
                "fpago=VALUES(fpago), cobrado=VALUES(cobrado), "
                "entrega=VALUES(entrega), cambio=VALUES(cambio)");
            ins.addBindValue(m_idTiendaLocal.load());
            ins.addBindValue(rec.value("ticket"));
            ins.addBindValue(
                rec.value("usuario").toInt() > 0 ? rec.value("usuario") : 1);
            ins.addBindValue(
                rec.value("cliente").toInt() > 0 ? rec.value("cliente") : 1);
            ins.addBindValue(rec.value("fecha"));
            ins.addBindValue(rec.value("hora"));
            ins.addBindValue(rec.value("base"));
            ins.addBindValue(rec.value("iva"));
            ins.addBindValue(rec.value("descuento"));
            ins.addBindValue(rec.value("total"));
            ins.addBindValue(rec.value("fpago"));
            ins.addBindValue(rec.value("cobrado"));
            ins.addBindValue(rec.value("entrega"));
            ins.addBindValue(rec.value("cambio"));
            ok = ins.exec();
          } else if (tabla == "lineasticket") {
            ins.prepare("INSERT INTO `lineasticket_nube` (id_tienda, id_local, "
                        "nticket, cod, descripcion, cantidad, iva, precio, "
                        "descuento, totallinea, fecha, hora) "
                        "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
                        "ON DUPLICATE KEY UPDATE nticket=VALUES(nticket), "
                        "cod=VALUES(cod), descripcion=VALUES(descripcion), "
                        "cantidad=VALUES(cantidad), iva=VALUES(iva), "
                        "precio=VALUES(precio), descuento=VALUES(descuento), "
                        "totallinea=VALUES(totallinea), fecha=VALUES(fecha), "
                        "hora=VALUES(hora)");
            ins.addBindValue(m_idTiendaLocal.load());
            ins.addBindValue(rec.value("id"));
            ins.addBindValue(rec.value("nticket"));
            ins.addBindValue(rec.value("cod"));
            ins.addBindValue(rec.value("descripcion"));
            ins.addBindValue(rec.value("cantidad"));
            ins.addBindValue(rec.value("iva"));
            ins.addBindValue(rec.value("precio"));
            ins.addBindValue(rec.value("descuento"));
            ins.addBindValue(rec.value("totallinea"));
            ins.addBindValue(rec.value("fecha"));
            ins.addBindValue(rec.value("hora"));
            ok = ins.exec();
          } else if (tabla == "arqueos") {
            ins.prepare(
                "INSERT INTO `arqueos_nube` (id_tienda, id_local, fecha, hora, "
                "ventasEfectivo, ventasTarjeta, entradas, efectivoReal, "
                "descuadre, efectivoContado, usuario) "
                "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
                "ON DUPLICATE KEY UPDATE fecha=VALUES(fecha), "
                "hora=VALUES(hora), ventasEfectivo=VALUES(ventasEfectivo), "
                "ventasTarjeta=VALUES(ventasTarjeta), "
                "entradas=VALUES(entradas), efectivoReal=VALUES(efectivoReal), "
                "descuadre=VALUES(descuadre), "
                "efectivoContado=VALUES(efectivoContado), "
                "usuario=VALUES(usuario)");
            ins.addBindValue(m_idTiendaLocal.load());
            ins.addBindValue(rec.value("id"));
            ins.addBindValue(rec.value("fecha"));
            ins.addBindValue(rec.value("hora"));
            ins.addBindValue(rec.value("ventasEfectivo"));
            ins.addBindValue(rec.value("ventasTarjeta"));
            ins.addBindValue(rec.value("entradas"));
            ins.addBindValue(rec.value("efectivoReal"));
            ins.addBindValue(rec.value("descuadre"));
            ins.addBindValue(rec.value("efectivoContado"));
            ins.addBindValue(rec.value("usuario"));
            ok = ins.exec();
          } else if (tabla == "pedidos") {
            ins.prepare(
                "INSERT INTO `pedidos_nube` (id_tienda, id_local, idProveedor, "
                "npedido, fechaPedido, nLineas, nArticulos, descuento, "
                "totalbase, totaliva, totalre, total, nFactura, notas) "
                "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
                "ON DUPLICATE KEY UPDATE idProveedor=VALUES(idProveedor), "
                "npedido=VALUES(npedido), fechaPedido=VALUES(fechaPedido), "
                "nLineas=VALUES(nLineas), nArticulos=VALUES(nArticulos), "
                "descuento=VALUES(descuento), totalbase=VALUES(totalbase), "
                "totaliva=VALUES(totaliva), totalre=VALUES(totalre), "
                "total=VALUES(total), nFactura=VALUES(nFactura), "
                "notas=VALUES(notas)");
            ins.addBindValue(m_idTiendaLocal.load());
            ins.addBindValue(rec.value("id"));
            ins.addBindValue(rec.value("idProveedor"));
            ins.addBindValue(rec.value("npedido"));
            ins.addBindValue(rec.value("fechaPedido"));
            ins.addBindValue(rec.value("nLineas"));
            ins.addBindValue(rec.value("nArticulos"));
            ins.addBindValue(rec.value("descuento"));
            ins.addBindValue(rec.value("totalbase"));
            ins.addBindValue(rec.value("totaliva"));
            ins.addBindValue(rec.value("totalre"));
            ins.addBindValue(rec.value("total"));
            ins.addBindValue(rec.value("nFactura"));
            ins.addBindValue(rec.value("notas"));
            ok = ins.exec();
          } else if (tabla == "lineaspedido") {
            ins.prepare(
                "INSERT INTO `lineaspedido_nube` (id_tienda, id_local, "
                "nDocumento, idProveedor, cod, descripcion, cantidad, "
                "bonificacion, lote, fc, costo, descuento1, base, tipoIva, "
                "totalbase, iva, re, pvp) "
                "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
                "ON DUPLICATE KEY UPDATE nDocumento=VALUES(nDocumento), "
                "idProveedor=VALUES(idProveedor), cod=VALUES(cod), "
                "descripcion=VALUES(descripcion), cantidad=VALUES(cantidad), "
                "bonificacion=VALUES(bonificacion), lote=VALUES(lote), "
                "fc=VALUES(fc), costo=VALUES(costo), "
                "descuento1=VALUES(descuento1), base=VALUES(base), "
                "tipoIva=VALUES(tipoIva), totalbase=VALUES(totalbase), "
                "iva=VALUES(iva), re=VALUES(re), pvp=VALUES(pvp)");
            ins.addBindValue(m_idTiendaLocal.load());
            ins.addBindValue(rec.value("id"));
            ins.addBindValue(rec.value("nDocumento"));
            ins.addBindValue(rec.value("idProveedor"));
            ins.addBindValue(rec.value("cod"));
            ins.addBindValue(rec.value("descripcion"));
            ins.addBindValue(rec.value("cantidad"));
            ins.addBindValue(rec.value("bonificacion"));
            ins.addBindValue(rec.value("lote"));
            ins.addBindValue(rec.value("fc"));
            ins.addBindValue(rec.value("costo"));
            ins.addBindValue(rec.value("descuento1"));
            ins.addBindValue(rec.value("base"));
            ins.addBindValue(rec.value("tipoIva"));
            ins.addBindValue(rec.value("totalbase"));
            ins.addBindValue(rec.value("iva"));
            ins.addBindValue(rec.value("re"));
            ins.addBindValue(rec.value("pvp"));
            ok = ins.exec();
          } else if (tabla == "facturas") {
            // Subida unidireccional de facturas de proveedor a la nube
            ins.prepare(
                "INSERT INTO `facturas_nube` (id_tienda, id_local, nFactura, "
                "fechaFactura, idProveedor, totalBase, totalIva, totalRe, "
                "total, vencimiento, pagada, notas) "
                "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
                "ON DUPLICATE KEY UPDATE nFactura=VALUES(nFactura), "
                "fechaFactura=VALUES(fechaFactura), "
                "idProveedor=VALUES(idProveedor), totalBase=VALUES(totalBase), "
                "totalIva=VALUES(totalIva), totalRe=VALUES(totalRe), "
                "total=VALUES(total), vencimiento=VALUES(vencimiento), "
                "pagada=VALUES(pagada), notas=VALUES(notas)");
            ins.addBindValue(m_idTiendaLocal.load());
            ins.addBindValue(rec.value("id"));
            ins.addBindValue(rec.value("nFactura"));
            ins.addBindValue(rec.value("fechaFactura"));
            ins.addBindValue(rec.value("idProveedor"));
            ins.addBindValue(rec.value("totalBase"));
            ins.addBindValue(rec.value("totalIva"));
            ins.addBindValue(rec.value("totalRe"));
            ins.addBindValue(rec.value("total"));
            ins.addBindValue(rec.value("vencimiento"));
            ins.addBindValue(rec.value("pagada"));
            ins.addBindValue(rec.value("notas"));
            ok = ins.exec();
          } else if (tabla == "albaranes") {
            // Subida unidireccional de albaranes de proveedor a la nube
            ins.prepare(
                "INSERT INTO `albaranes_nube` (id_tienda, id_local, nFactura, "
                "fechaFactura, idProveedor, totalBase, totalIva, totalRe, "
                "total, facturada, idFactura, notas) "
                "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
                "ON DUPLICATE KEY UPDATE nFactura=VALUES(nFactura), "
                "fechaFactura=VALUES(fechaFactura), "
                "idProveedor=VALUES(idProveedor), totalBase=VALUES(totalBase), "
                "totalIva=VALUES(totalIva), totalRe=VALUES(totalRe), "
                "total=VALUES(total), facturada=VALUES(facturada), "
                "idFactura=VALUES(idFactura), notas=VALUES(notas)");
            ins.addBindValue(m_idTiendaLocal.load());
            ins.addBindValue(rec.value("id"));
            ins.addBindValue(rec.value("nFactura"));
            ins.addBindValue(rec.value("fechaFactura"));
            ins.addBindValue(rec.value("idProveedor"));
            ins.addBindValue(rec.value("totalBase"));
            ins.addBindValue(rec.value("totalIva"));
            ins.addBindValue(rec.value("totalRe"));
            ins.addBindValue(rec.value("total"));
            ins.addBindValue(rec.value("facturada"));
            ins.addBindValue(rec.value("idFactura"));
            ins.addBindValue(rec.value("notas"));
            ok = ins.exec();
          } else if (tabla == "salidaGenero") {
            ins.prepare(
                "INSERT INTO `salidas_nube` (id_tienda_origen, id_local, cod, "
                "fechaEntrada, descripcion, cantidad, fechaCaducidad, pvp, "
                "idTienda_destino) "
                "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?) "
                "ON DUPLICATE KEY UPDATE cod=VALUES(cod), "
                "fechaEntrada=VALUES(fechaEntrada), "
                "descripcion=VALUES(descripcion), cantidad=VALUES(cantidad), "
                "fechaCaducidad=VALUES(fechaCaducidad), pvp=VALUES(pvp), "
                "idTienda_destino=VALUES(idTienda_destino)");
            ins.addBindValue(m_idTiendaLocal.load());
            ins.addBindValue(rec.value("id"));
            ins.addBindValue(rec.value("cod"));
            ins.addBindValue(rec.value("fechaEntrada"));
            ins.addBindValue(rec.value("descripcion"));
            ins.addBindValue(rec.value("cantidad"));
            ins.addBindValue(rec.value("fechaCaducidad"));
            ins.addBindValue(rec.value("pvp"));
            ins.addBindValue(rec.value("idTienda"));
            ok = ins.exec();
          } else if (tabla == "entradasSalidas") {
            ins.prepare(
                "INSERT INTO `entradasalida_nube` (id_tienda, id_local, fecha, "
                "hora, cantidad, idTiposRentrada, descripcion, usuario) "
                "VALUES (?, ?, ?, ?, ?, ?, ?, ?) "
                "ON DUPLICATE KEY UPDATE fecha=VALUES(fecha), "
                "hora=VALUES(hora), cantidad=VALUES(cantidad), "
                "idTiposRentrada=VALUES(idTiposRentrada), "
                "descripcion=VALUES(descripcion), usuario=VALUES(usuario)");
            ins.addBindValue(m_idTiendaLocal.load());
            ins.addBindValue(rec.value("identradasSalidas"));
            ins.addBindValue(rec.value("fecha"));
            ins.addBindValue(rec.value("hora"));
            ins.addBindValue(rec.value("cantidad"));
            ins.addBindValue(rec.value("idTiposRentrada"));
            ins.addBindValue(rec.value("descripcion"));
            ins.addBindValue(rec.value("usuario"));
            ok = ins.exec();
          } else if (tabla == "lotes") {
            ins.prepare(
                "INSERT INTO `stock_tiendas_nube` (id_tienda, id_local, cod, "
                "lote, fecha, cantidad) "
                "VALUES (?, ?, ?, ?, ?, ?) "
                "ON DUPLICATE KEY UPDATE cod=VALUES(cod), lote=VALUES(lote), "
                "fecha=VALUES(fecha), cantidad=VALUES(cantidad)");
            ins.addBindValue(m_idTiendaLocal.load());
            ins.addBindValue(rec.value("id"));
            ins.addBindValue(rec.value("ean"));
            ins.addBindValue(rec.value("lote"));

            QVariant fVal = rec.value("fecha");
            QString fStr = "2000-01-01";
            if (!fVal.isNull()) {
              if (fVal.userType() == QMetaType::QDate ||
                  fVal.userType() == QMetaType::QDateTime) {
                QDate d = fVal.toDate();
                if (d.isValid())
                  fStr = d.toString("yyyy-MM-dd");
              } else {
                QString s = fVal.toString();
                if (!s.isEmpty())
                  fStr = s;
              }
            }
            ins.addBindValue(fStr);
            ins.addBindValue(rec.value("cantidad"));
            ok = ins.exec();
          } else if (tabla == "ia_logs_peticiones") {
            ins.prepare(
                "INSERT INTO `ia_logs_peticiones` (id_tienda, id_local, "
                "usuario, "
                "modelo, peticion, respuesta, herramientas_usadas, tiempo_ms, "
                "fecha, hora, es_correcta, comentario_feedback, "
                "sugerencia_mejora) "
                "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
                "ON DUPLICATE KEY UPDATE "
                "es_correcta = VALUES(es_correcta), "
                "comentario_feedback = VALUES(comentario_feedback), "
                "sugerencia_mejora = VALUES(sugerencia_mejora)");
            int tiendaId = rec.value("id_tienda").toInt();
            if (tiendaId <= 0)
              tiendaId = m_idTiendaLocal;
            ins.addBindValue(tiendaId);
            ins.addBindValue(rec.value("id")); // id_local
            ins.addBindValue(rec.value("usuario"));
            ins.addBindValue(rec.value("modelo"));
            ins.addBindValue(rec.value("peticion"));
            ins.addBindValue(rec.value("respuesta"));
            ins.addBindValue(rec.value("herramientas_usadas"));
            ins.addBindValue(rec.value("tiempo_ms"));
            ins.addBindValue(rec.value("fecha"));
            ins.addBindValue(rec.value("hora"));
            ins.addBindValue(rec.value("es_correcta"));
            ins.addBindValue(rec.value("comentario_feedback"));
            ins.addBindValue(rec.value("sugerencia_mejora"));
            ok = ins.exec();
          } else if (tabla == "historico_stock") {
            ins.prepare(
                "INSERT INTO `historico_stock_nube` (id_tienda, id_local, ean, "
                "lote, "
                "fecha_caducidad_ant, fecha_caducidad_new, stock_ant, "
                "stock_new, motivo, "
                "notas, usuario, fecha_hora) "
                "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
                "ON DUPLICATE KEY UPDATE ean=VALUES(ean), lote=VALUES(lote), "
                "fecha_caducidad_ant=VALUES(fecha_caducidad_ant), "
                "fecha_caducidad_new=VALUES(fecha_caducidad_new), "
                "stock_ant=VALUES(stock_ant), stock_new=VALUES(stock_new), "
                "motivo=VALUES(motivo), notas=VALUES(notas), "
                "usuario=VALUES(usuario), "
                "fecha_hora=VALUES(fecha_hora)");
            ins.addBindValue(m_idTiendaLocal.load());
            ins.addBindValue(rec.value("id"));
            ins.addBindValue(rec.value("ean"));
            ins.addBindValue(rec.value("lote"));
            ins.addBindValue(rec.value("fecha_caducidad_ant"));
            ins.addBindValue(rec.value("fecha_caducidad_new"));
            ins.addBindValue(rec.value("stock_ant"));
            ins.addBindValue(rec.value("stock_new"));
            ins.addBindValue(rec.value("motivo"));
            ins.addBindValue(rec.value("notas"));
            ins.addBindValue(rec.value("usuario"));
            ins.addBindValue(rec.value("fecha_hora"));
            ok = ins.exec();
          }
          if (!ok) {
            QString err = QString("Error subiendo transacción a %1 (id %2): %3")
                              .arg(tabla, idReg, ins.lastError().text());
            qDebug() << "SyncManager:" << err;
            registrarLog(connLocal, "SyncError", usuario, err);
          }
        } else if (!regExecOk) {
          // Error de consulta en BD local: NO marcar como subido para reintentar
          ok = false;
          qWarning() << "SyncManager: error leyendo registro local" << tabla
                     << idReg << ":" << reg.lastError().text();
        } else {
          // La fila ya no existe en local: se da por procesada
          ok = true;
        }
      }
    } else if (accion == "DELETE") {
      QSqlQuery del(dbNube);
      if (tabla == "permisos" && idReg.contains(':')) {
        del.prepare("DELETE FROM `permisos` WHERE `rol` = ? AND `clave` = ?");
        del.addBindValue(idReg.section(':', 0, 0).toInt());
        del.addBindValue(idReg.section(':', 1));
      } else {
        QString pk = getPkTabla(tabla);
        del.prepare(QString("DELETE FROM `%1` WHERE `%2` = ?").arg(tabla, pk));
        del.addBindValue(idReg);
      }
      ok = del.exec();
    } else {
      QString pk = getPkTabla(tabla);
      QSqlQuery reg(dbLocal);
      // Usar consulta directa para evitar el bug del protocolo binario de
      // MySQL/MariaDB en Qt 6, el cual lee los campos de fecha como
      // QDateTime(Invalid) al usar prepare().
      QString sqlReg;
      if (tabla == "permisos" && idReg.contains(':')) {
        int rolPerm = idReg.section(':', 0, 0).toInt();
        QString clavePerm = escaparSql(idReg.section(':', 1));
        sqlReg =
            QString(
                "SELECT * FROM `permisos` WHERE `rol` = %1 AND `clave` = '%2'")
                .arg(rolPerm)
                .arg(clavePerm);
      } else {
        sqlReg = QString("SELECT * FROM `%1` WHERE `%2` = '%3'")
                     .arg(tabla, pk, escaparSql(idReg));
      }
      bool regExecOk = reg.exec(sqlReg);
      if (regExecOk && reg.first()) {
        QSqlRecord rec = reg.record();
        QStringList campos, valores, updates;
        QStringList excluidos = CAMPOS_EXCLUIDOS.value(tabla);
        for (int i = 0; i < rec.count(); ++i) {
          QString campo = rec.fieldName(i);
          if (excluidos.contains(campo.toLower()))
            continue;
          if (campo.toLower() == "id_tienda_origen" &&
              (rec.value(i).isNull() || rec.value(i).toInt() == 0)) {
            // Preservar id_tienda_origen = 0 en clientes creados desde la tienda online (WooCommerce)
            const bool esClienteWeb =
                (tabla == "clientes" &&
                 rec.indexOf("origen_web") >= 0 &&
                 rec.value("origen_web").toInt() == 1 &&
                 !rec.value(i).isNull() &&
                 rec.value(i).toInt() == 0);
            campos << "`id_tienda_origen`";
            valores << (esClienteWeb ? QStringLiteral("0")
                                     : QString::number(m_idTiendaLocal.load()));
            updates << "`id_tienda_origen` = VALUES(`id_tienda_origen`)";
            continue;
          }
          QVariant val = rec.value(i);
          QString vStr = "NULL";
          if (!val.isNull()) {
            if (val.userType() == QMetaType::QDate) {
              QDate d = val.toDate();
              if (d.isValid()) {
                vStr = "'" + d.toString("yyyy-MM-dd") + "'";
              }
            } else if (val.userType() == QMetaType::QDateTime) {
              QDateTime dt = val.toDateTime();
              // Si la fecha no es válida (p.ej. '0000-00-00'), la enviamos como
              // NULL para evitar errores de sintaxis/formato incorrecto en la
              // base de datos.
              if (dt.isValid()) {
                vStr = "'" + dt.toString("yyyy-MM-dd HH:mm:ss") + "'";
              } else {
                vStr = "NULL";
              }
            } else {
              vStr = "'" + escaparSql(val.toString()) + "'";
            }
          }
          if (tabla == "tiendas") {
            const QString campoLower = campo.toLower();
            // Las credenciales y certificados nunca deben subirse a la nube
            // para ninguna tienda (local o remota).
            static const QStringList camposCredenciales = {"usuario", "password",
                                                           "ssl_ca"};
            if (camposCredenciales.contains(campoLower)) {
              continue;
            }
            bool esLocal = (rec.value("local").toInt() == 1 ||
                            rec.value("id").toInt() == m_idTiendaLocal);
            if (esLocal) {
              if (campoLower == "local") {
                vStr =
                    "0"; // En la nube todas las tiendas deben tener local = 0
              } else {
                static const QStringList camposLocales = {"ip", "basedatos",
                                                          "puerto"};
                if (camposLocales.contains(campoLower)) {
                  continue; // Evitar subir IP/puerto/BD propios de la red local
                }
              }
            }
          }
          campos << "`" + campo + "`";
          valores << vStr;
          if (campo.toLower() != pk.toLower()) {
            updates << QString("`%1` = VALUES(`%1`)").arg(campo);
          }
        }
        QString sql =
            QString(
                "INSERT INTO `%1` (%2) VALUES (%3) ON DUPLICATE KEY UPDATE %4")
                .arg(tabla, campos.join(","), valores.join(","),
                     updates.join(","));
        QSqlQuery ins(dbNube);
        ok = ins.exec(sql);
        if (!ok) {
          QString err = QString("Error subiendo a %1 (id %2): %3")
                            .arg(tabla, idReg, ins.lastError().text());
          qDebug() << "SyncManager:" << err;
          if (tabla != "usuarios" && tabla != "tiendas") {
            qDebug() << "SQL fallido:" << sql;
          }
          registrarLog(connLocal, "SyncError", usuario, err);
        }
      } else if (!regExecOk) {
        // Error de consulta en BD local: NO marcar como subido para reintentar
        ok = false;
        qWarning() << "SyncManager: error leyendo registro local" << tabla
                   << idReg << ":" << reg.lastError().text();
      } else {
        ok = true;
      }
    }
    if (ok) {
      procesados << idCola;
      subidos++;
      erroresConsecutivos = 0;
    } else {
      erroresConsecutivos++;
      // Corte rápido: tras 3 fallos seguidos verificar si cayó la nube
      if (erroresConsecutivos >= 3) {
        QSqlQuery qPing(dbNube);
        if (!dbNube.isOpen() || !qPing.exec("SELECT 1")) {
          qWarning() << "SyncManager: pérdida de conectividad con la nube "
                        "durante subirCambios; se interrumpe el lote.";
          break;
        }
      }
    }
  }
  if (!procesados.isEmpty()) {
    // Actualizar en bloques de 200 IDs para evitar superar max_allowed_packet
    constexpr int TAM_LOTE = 200;
    for (int offset = 0; offset < procesados.size(); offset += TAM_LOTE) {
      QStringList sIds;
      const int fin = qMin(offset + TAM_LOTE, procesados.size());
      sIds.reserve(fin - offset);
      for (int k = offset; k < fin; ++k)
        sIds << QString::number(procesados.at(k));
      QSqlQuery(dbLocal).exec("UPDATE sync_cola SET subido = 1 WHERE id IN (" +
                              sIds.join(",") + ")");
    }
  }
  return subidos;
}

int SyncManager::subirUnificaciones(const QString &connLocal,
                                    const QString &connNube,
                                    const QString &usuario) {
  QSqlDatabase dbLocal = QSqlDatabase::database(connLocal);
  QSqlDatabase dbNube = QSqlDatabase::database(connNube);
  QSqlQuery cola(dbLocal);
  cola.exec("SELECT id, tabla, id_perdedor, id_ganador FROM sync_unificaciones "
            "WHERE subido = 0 ORDER BY fecha ASC");

  int subidos = 0;
  QList<qint64> procesados;
  while (cola.next()) {
    qint64 idCola = cola.value(0).toLongLong();
    QString tabla = cola.value(1).toString();
    QString perdedor = cola.value(2).toString();
    QString ganador = cola.value(3).toString();

    if (!dbNube.transaction()) {
      QString err = QString("Error iniciando transacción en nube para unificación %1: %2")
                        .arg(tabla, dbNube.lastError().text());
      qDebug() << "SyncManager:" << err;
      registrarLog(connLocal, "SyncError", usuario, err);
      continue;
    }

    bool okUnif = true;
    QSqlQuery ins(dbNube);
    ins.prepare(
        "INSERT INTO sync_unificaciones (tabla, id_perdedor, id_ganador) "
        "VALUES (?, ?, ?) "
        "ON DUPLICATE KEY UPDATE id_ganador = VALUES(id_ganador), fecha = "
        "CURRENT_TIMESTAMP");
    ins.addBindValue(tabla);
    ins.addBindValue(perdedor);
    ins.addBindValue(ganador);
    if (ins.exec()) {
      // Aplicar también la unificación en las tablas de la propia base de datos
      // de la Nube para que las referencias consolidadas y la tabla maestra en
      // NUBE queden limpias.
      UnificarMaestrosConfig cfg =
          UnificarMaestrosConfig::configParaTabla(tabla);
      if (!cfg.tablaMaestra.isEmpty()) {
        const QStringList tablasNube = dbNube.tables();
        QSqlQuery qNube(dbNube);
        for (const auto &dep : cfg.dependencias) {
          if (!tablasNube.contains(dep.tabla, Qt::CaseInsensitive))
            continue;
          QString valGanador = ganador;
          QString valPerdedor = perdedor;
          if (!dep.campoMaestroOrigen.isEmpty()) {
            QSqlQuery qVal(dbLocal);
            qVal.prepare(QString("SELECT %1 FROM %2 WHERE %3 = ?")
                             .arg(dep.campoMaestroOrigen, cfg.tablaMaestra,
                                  cfg.campoId));
            qVal.addBindValue(ganador);
            if ((qVal.exec() && qVal.next()) || ([&]() {
                  qVal = QSqlQuery(dbNube);
                  qVal.prepare(QString("SELECT %1 FROM %2 WHERE %3 = ?")
                                   .arg(dep.campoMaestroOrigen,
                                        cfg.tablaMaestra, cfg.campoId));
                  qVal.addBindValue(ganador);
                  return qVal.exec() && qVal.next();
                })()) {
              valGanador = qVal.value(0).toString();
            }
            QSqlQuery qValP(dbNube);
            qValP.prepare(QString("SELECT %1 FROM %2 WHERE %3 = ?")
                              .arg(dep.campoMaestroOrigen, cfg.tablaMaestra,
                                   cfg.campoId));
            qValP.addBindValue(perdedor);
            if (qValP.exec() && qValP.next()) {
              valPerdedor = qValP.value(0).toString();
            }
          }
          qNube.prepare(
              QString("UPDATE IGNORE `%1` SET `%2` = ? WHERE `%2` = ?")
                  .arg(dep.tabla, dep.campo));
          qNube.addBindValue(valGanador);
          qNube.addBindValue(valPerdedor);
          if (!qNube.exec()) {
            okUnif = false;
            break;
          }
        }

        // Actualizar tablas transaccionales consolidadas (*_nube) según la
        // tabla maestra unificada
        if (okUnif && tabla == "articulos") {
          const QList<QPair<QString, QString>> depsNube = {
              {"lineasticket_nube", "cod"},
              {"lineaspedido_nube", "cod"},
              {"salidas_nube", "cod"},
              {"stock_tiendas_nube", "cod"},
              {"historico_stock_nube", "ean"}};
          for (const auto &par : depsNube) {
            qNube.prepare(QString("UPDATE `%1` SET `%2` = ? WHERE `%2` = ?")
                              .arg(par.first, par.second));
            qNube.addBindValue(ganador);
            qNube.addBindValue(perdedor);
            if (!qNube.exec()) {
              okUnif = false;
              break;
            }
          }
        } else if (okUnif && tabla == "proveedores") {
          const QStringList tablasProv = {"pedidos_nube", "lineaspedido_nube",
                                          "facturas_nube", "albaranes_nube"};
          for (const QString &tNube : tablasProv) {
            qNube.prepare(QString("UPDATE `%1` SET `idProveedor` = ? WHERE `idProveedor` = ?").arg(tNube));
            qNube.addBindValue(ganador);
            qNube.addBindValue(perdedor);
            if (!qNube.exec()) {
              okUnif = false;
              break;
            }
          }
        } else if (okUnif && tabla == "clientes") {
          for (const QString &tNube : {QStringLiteral("tickets_nube"), QStringLiteral("ticketss_nube")}) {
            qNube.prepare(QString("UPDATE `%1` SET `cliente` = ? WHERE `cliente` = ?").arg(tNube));
            qNube.addBindValue(ganador);
            qNube.addBindValue(perdedor);
            if (!qNube.exec()) {
              okUnif = false;
              break;
            }
          }
        } else if (okUnif && tabla == "fpago") {
          for (const QString &tNube : {QStringLiteral("tickets_nube"), QStringLiteral("ticketss_nube")}) {
            qNube.prepare(QString("UPDATE `%1` SET `fpago` = ? WHERE `fpago` = ?").arg(tNube));
            qNube.addBindValue(ganador);
            qNube.addBindValue(perdedor);
            if (!qNube.exec()) {
              okUnif = false;
              break;
            }
          }
        } else if (okUnif && tabla == "usuarios") {
          for (const QString &tNube : {QStringLiteral("tickets_nube"), QStringLiteral("ticketss_nube")}) {
            qNube.prepare(QString("UPDATE `%1` SET `usuario` = ? WHERE `usuario` = ?").arg(tNube));
            qNube.addBindValue(ganador);
            qNube.addBindValue(perdedor);
            if (!qNube.exec()) {
              okUnif = false;
              break;
            }
          }
        }

        // Eliminar el registro perdedor en la nube (o renombrarlo si el ganador
        // aún no existía en la nube)
        if (okUnif) {
          QSqlQuery qCheckG(dbNube);
          qCheckG.prepare(QString("SELECT COUNT(*) FROM `%1` WHERE `%2` = ?")
                              .arg(cfg.tablaMaestra, cfg.campoId));
          qCheckG.addBindValue(ganador);
          if (qCheckG.exec() && qCheckG.next() && qCheckG.value(0).toInt() == 0) {
            qNube.prepare(QString("UPDATE `%1` SET `%2` = ? WHERE `%2` = ?")
                              .arg(cfg.tablaMaestra, cfg.campoId));
            qNube.addBindValue(ganador);
            qNube.addBindValue(perdedor);
            okUnif = qNube.exec();
          } else {
            qNube.prepare(QString("DELETE FROM `%1` WHERE `%2` = ?")
                              .arg(cfg.tablaMaestra, cfg.campoId));
            qNube.addBindValue(perdedor);
            okUnif = qNube.exec();
          }
        }
      }

      if (okUnif && dbNube.commit()) {
        procesados << idCola;
        subidos++;
      } else {
        const QString errTxt = dbNube.lastError().text();
        dbNube.rollback();
        QString err = QString("Error aplicando unificación en nube %1 (%2 -> %3): %4")
                          .arg(tabla, perdedor, ganador, errTxt);
        qDebug() << "SyncManager:" << err;
        registrarLog(connLocal, "SyncError", usuario, err);
      }
    } else {
      dbNube.rollback();
      QString err = QString("Error subiendo unificación %1 (%2 -> %3): %4")
                        .arg(tabla, perdedor, ganador, ins.lastError().text());
      qDebug() << "SyncManager:" << err;
      registrarLog(connLocal, "SyncError", usuario, err);
    }
  }
  if (!procesados.isEmpty()) {
    QStringList sIds;
    for (qint64 id : procesados)
      sIds << QString::number(id);
    QSqlQuery(dbLocal).exec(
        "UPDATE sync_unificaciones SET subido = 1 WHERE id IN (" +
        sIds.join(",") + ")");
  }
  return subidos;
}

int SyncManager::bajarBorrados(const QString &connLocal,
                               const QString &connNube,
                               const QString &usuario) {
  QSqlDatabase dbLocal = QSqlDatabase::database(connLocal);
  QSqlDatabase dbNube = QSqlDatabase::database(connNube);

  QDateTime watermark = ultimaSync("sync_borrados", connLocal, usuario);
  QSqlQuery qN(dbNube);
  QString sql =
      QString("SELECT tabla, id_registro, UNIX_TIMESTAMP(fecha) AS f_ts "
              "FROM sync_borrados WHERE fecha > '%1' ORDER BY fecha ASC")
          .arg(watermark.toUTC().toString("yyyy-MM-dd HH:mm:ss"));
  if (!qN.exec(sql)) {
    QString err = "Error consultando sync_borrados: " + qN.lastError().text();
    qDebug() << "SyncManager:" << err;
    registrarLog(connLocal, "SyncError", usuario, err);
    return 0;
  }

  struct Borrado {
    QString tabla;
    QString idReg;
    qint64 ts;
  };
  QList<Borrado> borradosPendientes;
  qint64 maxTs = watermark.toUTC().toSecsSinceEpoch();
  while (qN.next()) {
    QString t = qN.value(0).toString();
    QString idReg = qN.value(1).toString();
    qint64 fTs = qN.value(2).toLongLong();
    if (getPkTabla(t).isEmpty())
      continue;
    borradosPendientes << Borrado{t, idReg, fTs};
    if (fTs > maxTs)
      maxTs = fTs;
  }

  int borrados = 0;
  int conservados = 0;
  bool huboErrorBorrados = false;
  if (!borradosPendientes.isEmpty()) {
    // SkipSyncGuard evita que el DELETE local re-encuele en sync_cola
    // (el borrado ya está registrado como tombstone en la nube).
    SkipSyncGuard guard(connLocal);

    QSqlQuery qTsLocal(dbLocal);
    QSqlQuery qDel(dbLocal);
    QSqlQuery qPurge(dbLocal);
    qPurge.prepare("DELETE FROM sync_cola WHERE tabla = ? AND id_registro = ? "
                   "AND subido = 0");

    for (const Borrado &b : borradosPendientes) {
      QString pk = getPkTabla(b.tabla);

      // ── Resolución de conflictos: edición local más nueva gana ──
      // Si la fila local fue modificada después del borrado en la nube,
      // se conserva: la edición local pendiente en sync_cola se re-subirá
      // y recreará la fila en la nube (filosofía "lo más nuevo gana").
      if (b.tabla == "permisos" && b.idReg.contains(':')) {
        qTsLocal.prepare("SELECT UNIX_TIMESTAMP(updated_at) FROM `permisos` "
                         "WHERE `rol` = ? AND `clave` = ?");
        qTsLocal.addBindValue(b.idReg.section(':', 0, 0).toInt());
        qTsLocal.addBindValue(b.idReg.section(':', 1));
      } else {
        qTsLocal.prepare(
            QString(
                "SELECT UNIX_TIMESTAMP(updated_at) FROM `%1` WHERE `%2` = ?")
                .arg(b.tabla, pk));
        qTsLocal.addBindValue(b.idReg);
      }
      bool localMasNuevo = false;
      if (qTsLocal.exec() && qTsLocal.first() && !qTsLocal.value(0).isNull()) {
        if (qTsLocal.value(0).toLongLong() > b.ts)
          localMasNuevo = true;
      }
      if (localMasNuevo) {
        conservados++;
        continue;
      }

      if (b.tabla == "permisos" && b.idReg.contains(':')) {
        qDel.prepare("DELETE FROM `permisos` WHERE `rol` = ? AND `clave` = ?");
        qDel.addBindValue(b.idReg.section(':', 0, 0).toInt());
        qDel.addBindValue(b.idReg.section(':', 1));
      } else {
        qDel.prepare(
            QString("DELETE FROM `%1` WHERE `%2` = ?").arg(b.tabla, pk));
        qDel.addBindValue(b.idReg);
      }
      if (qDel.exec()) {
        // Purga de pendientes obsoletos: evita que un INSERT/UPDATE que
        // quedara sin subir re-cree la fila borrada en la nube.
        qPurge.bindValue(0, b.tabla);
        qPurge.bindValue(1, b.idReg);
        qPurge.exec();
        if (qDel.numRowsAffected() > 0)
          borrados++;
      } else {
        huboErrorBorrados = true;
        QString err = QString("Error aplicando borrado en %1 (id %2): %3")
                          .arg(b.tabla, b.idReg, qDel.lastError().text());
        qDebug() << "SyncManager:" << err;
        registrarLog(connLocal, "SyncError", usuario, err);
      }
    }
  }

  // Solo avanzar el watermark si todos los borrados se aplicaron sin errores
  if (!huboErrorBorrados) {
    actualizarUltimaSync("sync_borrados",
                         QDateTime::fromSecsSinceEpoch(maxTs, QTimeZone::utc()),
                         connLocal);
  }
  if (borrados > 0)
    qDebug() << "SyncManager: Borrados aplicados localmente:" << borrados;
  if (conservados > 0)
    qDebug() << "SyncManager: Borrados conservados por edición local más nueva:"
             << conservados;
  return borrados;
}

int SyncManager::bajarPagosFacturas(const QString &connLocal,
                                    const QString &connNube,
                                    const QString &usuario) {
  const int idTienda = m_idTiendaLocal.load();
  if (idTienda <= 0)
    return 0;

  QSqlDatabase dbLocal = QSqlDatabase::database(connLocal);
  QSqlDatabase dbNube = QSqlDatabase::database(connNube);

  // Consultar únicamente las facturas de esta tienda modificadas en la nube
  // desde el último watermark (en UTC, coherente con SET time_zone = '+00:00')
  QDateTime watermark = ultimaSync("facturas_nube_pagos", connLocal, usuario);
  QSqlQuery qN(dbNube);
  qN.prepare("SELECT id_local, pagada, UNIX_TIMESTAMP(updated_at) AS f_ts "
             "FROM facturas_nube "
             "WHERE id_tienda = ? AND updated_at > ? "
             "ORDER BY updated_at ASC");
  qN.addBindValue(idTienda);
  qN.addBindValue(watermark.toUTC().toString("yyyy-MM-dd HH:mm:ss"));

  if (!qN.exec()) {
    QString err =
        "Error consultando pagos en facturas_nube: " + qN.lastError().text();
    qDebug() << "SyncManager:" << err;
    registrarLog(connLocal, "SyncError", usuario, err);
    return 0;
  }

  struct CambioPago {
    int idLocal;
    int pagada;
    qint64 ts;
  };
  QList<CambioPago> pendientes;
  qint64 maxTs = watermark.toUTC().toSecsSinceEpoch();
  while (qN.next()) {
    int idLocal = qN.value(0).toInt();
    int pagada = qN.value(1).toInt();
    qint64 fTs = qN.value(2).toLongLong();
    if (idLocal <= 0)
      continue;
    pendientes << CambioPago{idLocal, pagada, fTs};
    if (fTs > maxTs)
      maxTs = fTs;
  }

  int actualizadas = 0;
  bool huboErrores = false;
  if (!pendientes.isEmpty()) {
    // SkipSyncGuard evita que el UPDATE local re-encole en sync_cola
    SkipSyncGuard guard(connLocal);
    QSqlQuery qUpd(dbLocal);
    qUpd.prepare("UPDATE facturas SET pagada = ? WHERE id = ? AND pagada <> ?");

    for (const CambioPago &c : pendientes) {
      qUpd.bindValue(0, c.pagada);
      qUpd.bindValue(1, c.idLocal);
      qUpd.bindValue(2, c.pagada);
      if (qUpd.exec()) {
        if (qUpd.numRowsAffected() > 0)
          actualizadas++;
      } else {
        huboErrores = true;
        QString err = QString("Error aplicando pago en factura local id %1: %2")
                          .arg(c.idLocal)
                          .arg(qUpd.lastError().text());
        qDebug() << "SyncManager:" << err;
        registrarLog(connLocal, "SyncError", usuario, err);
      }
    }
  }

  // Solo avanzar el watermark si todas las actualizaciones se aplicaron bien
  if (!huboErrores) {
    actualizarUltimaSync("facturas_nube_pagos",
                         QDateTime::fromSecsSinceEpoch(maxTs, QTimeZone::utc()),
                         connLocal);
  }
  if (actualizadas > 0) {
    qDebug() << "SyncManager: Estados de pago bajados de facturas_nube:"
             << actualizadas;
  }
  return actualizadas;
}

void SyncManager::purgarCola(const QString &connLocal, const QString &usuario) {
  QSqlDatabase dbLocal = QSqlDatabase::database(connLocal);

  // Solo purgar una vez al día: el watermark evita recorrer/borrar la tabla en
  // cada ciclo (5 min).
  QDateTime ultimaPurga = ultimaSync("sync_cola_purga", connLocal, usuario);
  if (ultimaPurga.isValid() &&
      ultimaPurga.secsTo(QDateTime::currentDateTimeUtc()) < 24 * 3600)
    return;

  // Borrar registros ya subidos (subido=1) con más de 7 días de antigüedad.
  // Los pendientes (subido=0) nunca se tocan: aún deben subirse a la nube.
  QSqlQuery q(dbLocal);
  int borradosCola = 0;
  if (q.exec("DELETE FROM sync_cola WHERE subido = 1 AND fecha < "
             "DATE_SUB(NOW(), INTERVAL 7 DAY)")) {
    borradosCola = q.numRowsAffected();
    if (borradosCola > 0)
      qDebug() << "SyncManager: Purga de sync_cola:" << borradosCola
               << "registros eliminados";
  } else {
    QString err = "Error purgando sync_cola: " + q.lastError().text();
    qWarning() << "SyncManager:" << err;
    registrarLog(connLocal, "SyncError", usuario, err);
  }

  // Idem para las unificaciones de maestros ya propagadas
  int borradosUnif = 0;
  if (q.exec("DELETE FROM sync_unificaciones WHERE subido = 1 AND fecha < "
             "DATE_SUB(NOW(), INTERVAL 7 DAY)")) {
    borradosUnif = q.numRowsAffected();
    if (borradosUnif > 0)
      qDebug() << "SyncManager: Purga de sync_unificaciones:" << borradosUnif
               << "registros eliminados";
  } else {
    QString err = "Error purgando sync_unificaciones: " + q.lastError().text();
    qWarning() << "SyncManager:" << err;
    registrarLog(connLocal, "SyncError", usuario, err);
  }

  actualizarUltimaSync("sync_cola_purga", QDateTime::currentDateTimeUtc(),
                       connLocal);
}

void SyncManager::registrarLog(const QString &connLocal,
                               const QString &categoria, const QString &usuario,
                               const QString &mensaje) {
  QSqlDatabase db = QSqlDatabase::database(connLocal);
  if (!db.isOpen())
    return;

  QSqlQuery q(db);
  q.prepare("INSERT INTO logs (categoria, usuario, mensaje) VALUES (?, ?, ?)");
  q.addBindValue(categoria);
  q.addBindValue(usuario);
  q.addBindValue(mensaje);
  if (!q.exec()) {
    qWarning() << "SyncManager: Error al insertar log:" << q.lastError().text();
  }
}

int SyncManager::bajarCambios(const QString &connLocal, const QString &connNube,
                              const QString &usuario) {
  cargarIdTiendaLocal(connLocal);
  QSqlDatabase dbLocal = QSqlDatabase::database(connLocal);
  QSqlDatabase dbNube = QSqlDatabase::database(connNube);
  int bajados = 0;
  QDateTime ahora = QDateTime::currentDateTime();

  // Aplicar primero los borrados (tombstones) para que las filas re-creadas
  // se vuelvan a insertar después por el loop de tablas.
  int borrados = bajarBorrados(connLocal, connNube, usuario);

  // Bajar cambios del estado 'pagada' realizados en la nube sobre facturas
  // de esta tienda (p.ej. marcados desde modo Nube en otro puesto).
  bajados += bajarPagosFacturas(connLocal, connNube, usuario);

  QDateTime maxUpdate = ultimaSync("sync_unificaciones", connLocal, usuario);
  QSqlQuery qNU(dbNube);
  // Usar UNIX_TIMESTAMP(fecha) para evitar el bug del protocolo binario con
  // QDateTime(Invalid) y mantener coherencia estricta en UTC (+00:00).
  QString sqlU =
      QString("SELECT tabla, id_perdedor, id_ganador, UNIX_TIMESTAMP(fecha) AS "
              "f_ts "
              "FROM sync_unificaciones WHERE fecha > '%1' ORDER BY fecha ASC")
          .arg(maxUpdate.toUTC().toString("yyyy-MM-dd HH:mm:ss"));

  if (qNU.exec(sqlU)) {
    // SkipSyncGuard evita que los UPDATE/DELETE locales de la unificación
    // re-encuelen en sync_cola (el cambio ya se ha propagado desde la nube).
    SkipSyncGuard guardUnif(connLocal);
    while (qNU.next()) {
      QString t = qNU.value(0).toString();
      QString p = qNU.value(1).toString();
      QString g = qNU.value(2).toString();
      QDateTime f = QDateTime::fromSecsSinceEpoch(qNU.value(3).toLongLong(),
                                                  QTimeZone::utc());

      UnificarMaestrosConfig cfg = UnificarMaestrosConfig::configParaTabla(t);
      if (cfg.tablaMaestra.isEmpty())
        continue;

      const QStringList tablasLocales = dbLocal.tables();
      if (!dbLocal.transaction()) {
        qWarning() << "SyncManager: no se pudo iniciar transacción en sync_unificaciones:"
                   << dbLocal.lastError().text();
        break;
      }
      QSqlQuery qL(dbLocal);
      qL.exec("SET FOREIGN_KEY_CHECKS = 0");
      bool ok = true;

      // Si el registro ganador aún no existe en local pero el perdedor sí (ej.
      // cambio de código de artículo), renombrar la PK del perdedor al ganador
      // antes de actualizar dependencias
      bool existeGanadorLocal = false;
      qL.prepare(QString("SELECT COUNT(*) FROM `%1` WHERE `%2` = ?")
                     .arg(cfg.tablaMaestra, cfg.campoId));
      qL.addBindValue(g);
      if (qL.exec() && qL.next() && qL.value(0).toInt() > 0) {
        existeGanadorLocal = true;
      }
      if (!existeGanadorLocal) {
        qL.prepare(QString("UPDATE `%1` SET `%2` = ? WHERE `%2` = ?")
                       .arg(cfg.tablaMaestra, cfg.campoId));
        qL.addBindValue(g);
        qL.addBindValue(p);
        if (!qL.exec()) {
          ok = false;
        }
      }

      if (ok) {
        for (const auto &dep : cfg.dependencias) {
        if (!tablasLocales.contains(dep.tabla, Qt::CaseInsensitive))
          continue;

        QString valGanador = g;
        QString valPerdedor = p;
        if (!dep.campoMaestroOrigen.isEmpty()) {
          // Resolver el valor descriptivo/login desde la tabla maestra (local o
          // nube)
          auto obtenerValorMaestro = [&](const QString &idBuscado,
                                         QString &outVal) -> bool {
            QSqlQuery qM(dbLocal);
            qM.prepare(QString("SELECT `%1` FROM `%2` WHERE `%3` = ?")
                           .arg(dep.campoMaestroOrigen, cfg.tablaMaestra,
                                cfg.campoId));
            qM.addBindValue(idBuscado);
            if (qM.exec() && qM.next() && !qM.value(0).toString().isEmpty()) {
              outVal = qM.value(0).toString();
              return true;
            }
            QSqlQuery qMN(dbNube);
            qMN.prepare(QString("SELECT `%1` FROM `%2` WHERE `%3` = ?")
                            .arg(dep.campoMaestroOrigen, cfg.tablaMaestra,
                                 cfg.campoId));
            qMN.addBindValue(idBuscado);
            if (qMN.exec() && qMN.next() &&
                !qMN.value(0).toString().isEmpty()) {
              outVal = qMN.value(0).toString();
              return true;
            }
            return false;
          };
          if (!obtenerValorMaestro(g, valGanador) ||
              !obtenerValorMaestro(p, valPerdedor)) {
            continue;
          }
        }

        // UPDATE IGNORE evita abortar si dep.campo es PK/UNIQUE (como
        // precios_tienda o ia_embeddings)
        QString sqlU = QString("UPDATE IGNORE `%1` SET `%2` = ? WHERE `%2` = ?")
                           .arg(dep.tabla, dep.campo);
        qL.prepare(sqlU);
        qL.bindValue(0, valGanador);
        qL.bindValue(1, valPerdedor);
        if (!qL.exec()) {
          ok = false;
          break;
        }
        if (dep.tabla == "precios_tienda" || dep.tabla == "ia_embeddings") {
          qL.prepare(QString("DELETE FROM `%1` WHERE `%2` = ?")
                         .arg(dep.tabla, dep.campo));
          qL.bindValue(0, valPerdedor);
          if (!qL.exec()) {
            ok = false;
            break;
          }
        }
      }
      } // if (ok)
      if (ok && existeGanadorLocal) {
        QString sqlD = QString("DELETE FROM `%1` WHERE `%2` = ?")
                           .arg(cfg.tablaMaestra, cfg.campoId);
        qL.prepare(sqlD);
        qL.bindValue(0, p);
        ok = qL.exec();
      }
      qL.exec("SET FOREIGN_KEY_CHECKS = 1");

      if (ok && dbLocal.commit()) {
        if (f > maxUpdate)
          maxUpdate = f;
      } else {
        dbLocal.rollback();
        qWarning() << "SyncManager: error aplicando unificación" << t << p << "->" << g
                   << "; se detiene sync_unificaciones para reintentar.";
        break;
      }
    }
    actualizarUltimaSync("sync_unificaciones", maxUpdate, connLocal);
  }

  for (const QString &tabla : TABLAS_MAESTRAS) {
    QDateTime ultimaSyncActual = ultimaSync(tabla, connLocal, usuario);
    QDateTime desde = ultimaSyncActual.addSecs(-120); // 2 min overlap
    QSqlQuery qN(dbNube);

    qDebug() << "   -> Consultando tabla:" << tabla << "desde"
             << desde.toString("yyyy-MM-dd HH:mm:ss");

    // Usar consulta directa para evitar el bug del protocolo binario de MariaDB
    // que devuelve QDateTime(Invalid) UNIX_TIMESTAMP(updated_at) devuelve un
    // entero, inmune a ese bug, y permite comparar local vs nube de forma
    // independiente de la zona horaria.
    QString sqlN =
        QString("SELECT *, UNIX_TIMESTAMP(updated_at) AS up_ts FROM `%1` WHERE "
                "updated_at > '%2' ORDER BY updated_at ASC")
            .arg(tabla, desde.toUTC().toString("yyyy-MM-dd HH:mm:ss"));
    if (!qN.exec(sqlN)) {
      QString err = QString("Error consultando tabla %1 en la nube: %2")
                        .arg(tabla, qN.lastError().text());
      qDebug() << "SyncManager:" << err;
      registrarLog(connLocal, "SyncError", usuario, err);
      continue;
    }

    QString pk = getPkTabla(tabla);
    QStringList excluidos = CAMPOS_EXCLUIDOS.value(tabla);
    QSqlRecord recLoc = dbLocal.record(tabla);
    QStringList avisosPrecios;
    QDateTime maxUpdate = desde;
    int bajadosTabla = 0;
    bool huboErrorTabla = false;

    // Consultas preparadas para la resolución de conflictos local.
    // Devuelven enteros (UNIX_TIMESTAMP y COUNT), inmunes al bug de
    // parseo de fechas de los prepared statements.
    const bool esPermisos = (tabla == "permisos");
    QSqlQuery qTsLocal(dbLocal);
    if (esPermisos) {
      qTsLocal.prepare("SELECT UNIX_TIMESTAMP(updated_at) FROM `permisos` WHERE rol = ? AND clave = ?");
    } else {
      qTsLocal.prepare(
          QString("SELECT UNIX_TIMESTAMP(updated_at) FROM `%1` WHERE `%2` = ?")
              .arg(tabla, pk));
    }
    QSqlQuery qPendiente(dbLocal);
    qPendiente.prepare("SELECT COUNT(*) FROM sync_cola WHERE tabla = ? AND "
                       "id_registro = ? AND subido = 0");

    {
      // SkipSyncGuard desactiva los triggers de sync durante la escritura local
      // y garantiza el reset de @skip_sync en todos los caminos (RAII).
      SkipSyncGuard guard(connLocal);
      while (qN.next()) {
        QSqlRecord rec = qN.record();
        QString idReg = esPermisos
                            ? QString("%1:%2")
                                  .arg(rec.value("rol").toInt())
                                  .arg(rec.value("clave").toString())
                            : rec.value(pk).toString();
        qint64 recUpdTs = rec.value("up_ts").toLongLong();
        QDateTime recUpd =
            QDateTime::fromSecsSinceEpoch(recUpdTs, QTimeZone::utc());

        // ── Resolución de conflictos por updated_at ──
        // Solo se evita la sobrescritura cuando existe una edición local
        // PENDIENTE (sync_cola subido=0) y la local no es más antigua que
        // la remota: gana lo local y la edición pendiente se re-subirá sola.
        // Sin edición pendiente, se aplica el remoto siempre (permite
        // refrescar filas con el mismo updated_at dentro del mismo segundo).
        if (esPermisos) {
          qTsLocal.bindValue(0, rec.value("rol").toInt());
          qTsLocal.bindValue(1, rec.value("clave").toString());
        } else {
          qTsLocal.bindValue(0, idReg);
        }
        bool tieneLocal = (qTsLocal.exec() && qTsLocal.first() &&
                           !qTsLocal.value(0).isNull());
        if (tieneLocal) {
          qint64 localTs = qTsLocal.value(0).toLongLong();
          if (localTs >= recUpdTs) {
            qPendiente.bindValue(0, tabla);
            qPendiente.bindValue(1, idReg);
            bool pendiente = (qPendiente.exec() && qPendiente.first() &&
                              qPendiente.value(0).toInt() > 0);
            if (pendiente)
              continue; // la edición local pendiente ganará al re-subirse
          } else {
            // Remoto más nuevo: se aplica y se descartan las ediciones
            // locales obsoletas que aún estuvieran pendientes en sync_cola,
            // para que no se re-suban datos antiguos encima de los nuevos.
            qPendiente.bindValue(0, tabla);
            qPendiente.bindValue(1, idReg);
            if (qPendiente.exec() && qPendiente.first() &&
                qPendiente.value(0).toInt() > 0) {
              QSqlQuery qLimpiar(dbLocal);
              qLimpiar.prepare("DELETE FROM sync_cola WHERE tabla = ? AND "
                               "id_registro = ? AND subido = 0");
              qLimpiar.addBindValue(tabla);
              qLimpiar.addBindValue(idReg);
              qLimpiar.exec();
            }
          }
        }

        // Variables para alerta de precios
        double pOld = 0;
        bool existeLoc = false;
        if (tabla == "articulos") {
          QSqlQuery qP(dbLocal);
          qP.prepare("SELECT pvp FROM articulos WHERE cod = ?");
          qP.addBindValue(idReg);
          if (qP.exec() && qP.first()) {
            pOld = qP.value(0).toDouble();
            existeLoc = true;
          }
        }

        QStringList campos, valores, updates;
        for (int i = 0; i < rec.count(); ++i) {
          QString campo = rec.fieldName(i);

          // up_ts es una columna sintética añadida por nosotros, no existe en
          // la tabla.
          if (campo == "up_ts")
            continue;
          // NUNCA sincronizar el ID físico local ni la PK aquí (se añade luego)
          if (campo == pk || campo.toLower() == "id" + tabla.toLower())
            continue;
          if (recLoc.indexOf(campo) == -1 ||
              excluidos.contains(campo.toLower()))
            continue;
          if (tabla == "tiendas") {
            // Los flags 'local' y 'master' son propios de la configuración de
            // topología y NUNCA deben sobrescribirse desde la nube
            if (campo.toLower() == "local" || campo.toLower() == "master") {
              continue;
            }
            QStringList camposConexion = {"ip",        "usuario", "password",
                                          "basedatos", "puerto",  "ssl_ca"};
            bool esLocal = (idReg.toInt() == m_idTiendaLocal);
            if (esLocal && camposConexion.contains(campo.toLower())) {
              continue;
            }
            // Para tiendas remotas, no sobrescribir credenciales/IPs locales
            // válidas con valores vacíos de la nube
            if (!esLocal && camposConexion.contains(campo.toLower()) &&
                rec.value(i).toString().trimmed().isEmpty()) {
              continue;
            }
          }

          QVariant val = rec.value(i);
          QString vStr = "NULL";
          if (!val.isNull()) {
            if (val.userType() == QMetaType::QDate) {
              QDate d = val.toDate();
              if (d.isValid()) {
                vStr = "'" + d.toString("yyyy-MM-dd") + "'";
              }
            } else if (val.userType() == QMetaType::QDateTime) {
              QDateTime dt = val.toDateTime();
              // Evitar que fechas no válidas (como '0000-00-00') generen un
              // string vacío y provoquen un error de "Incorrect date value: ''"
              // al insertar en la base de datos local.
              if (dt.isValid()) {
                vStr = "'" + dt.toString("yyyy-MM-dd HH:mm:ss") + "'";
              } else {
                vStr = "NULL";
              }
            } else {
              vStr = "'" + escaparSql(val.toString()) + "'";
            }
          }
          campos << "`" + campo + "`";
          valores << vStr;
          updates << QString("`%1` = VALUES(`%1`)").arg(campo);
        }

        if (!excluidos.contains(pk.toLower())) {
          campos << "`" + pk + "`";
          valores << "'" + escaparSql(idReg) + "'";
        }

        QString sql =
            QString(
                "INSERT INTO `%1` (%2) VALUES (%3) ON DUPLICATE KEY UPDATE %4")
                .arg(tabla, campos.join(","), valores.join(","),
                     updates.join(","));

        QSqlQuery qIns(dbLocal);
        if (qIns.exec(sql)) {
          if (recUpd > maxUpdate)
            maxUpdate = recUpd;
          if (recUpd > ultimaSyncActual) {
            bajadosTabla++;
          }
          if (tabla == "articulos" && existeLoc) {
            double pNew = rec.value("pvp").toDouble();
            if (qAbs(pOld - pNew) > 0.01) {
              int idOrigen = rec.value("id_tienda_origen").toInt();
              QString tiendaName = "Desconocida";
              if (idOrigen > 0) {
                QSqlQuery qTienda(dbLocal);
                qTienda.prepare("SELECT nombre FROM tiendas WHERE id = ?");
                qTienda.addBindValue(idOrigen);
                if (qTienda.exec() && qTienda.next()) {
                  tiendaName = qTienda.value(0).toString();
                } else {
                  tiendaName = QString("Tienda %1").arg(idOrigen);
                }
              }
              avisosPrecios << QString("- %1: %2 -> %3 (desde %4)")
                                   .arg(rec.value("descripcion").toString())
                                   .arg(pOld)
                                   .arg(pNew)
                                   .arg(tiendaName);
            }
          }
        } else {
          huboErrorTabla = true;
          QString err = QString("ERROR bajando %1 (id %2): %3")
                            .arg(tabla, idReg, qIns.lastError().text());
          qDebug() << "SyncManager:" << err;
          registrarLog(connLocal, "SyncError", usuario, err);
        }
      }
    }

    if (!avisosPrecios.isEmpty()) {
      qDebug() << "   [i] Creando nota de aviso para" << avisosPrecios.size()
               << "cambios de precio...";
      QSqlQuery qNot(dbLocal);
      // El esquema real usa enum('Alta','Normal','Baja') para prioridad
      // y enum('Pendiente','Completada') para estado.
      qNot.prepare("INSERT INTO notas (titulo, descripcion, usuario, "
                   "fecha_limite, prioridad, estado) VALUES (?,?,?,?,?,?)");
      qNot.addBindValue("Cambio de precios nube");
      qNot.addBindValue("Nuevos precios:\n" + avisosPrecios.join("\n"));
      qNot.addBindValue("SISTEMA");
      qNot.addBindValue(ahora.toString("yyyy-MM-dd")); // fecha_limite es DATE
      qNot.addBindValue("Alta");
      qNot.addBindValue("Pendiente");

      if (!qNot.exec()) {
        QString err =
            "Error al crear nota de precios: " + qNot.lastError().text();
        qWarning() << "   [!]" << err;
        registrarLog(connLocal, "SyncError", usuario, err);
      } else {
        qDebug() << "   [+] Nota de aviso creada correctamente.";
        avisosPrecios.clear(); // Limpiar para que no se repita en la siguiente
                               // tabla si hubiera errores
      }
    }

    // 2.4: watermark por tabla, solo avanza si esta tabla bajó registros
    // nuevos y NO hubo errores (si falló alguna fila se reintentará en el
    // siguiente ciclo).
    if (bajadosTabla > 0 && !huboErrorTabla) {
      // Salvaguarda anti-retroceso: el watermark nunca debe ser menor que el
      // actual.
      if (maxUpdate < ultimaSyncActual)
        maxUpdate = ultimaSyncActual;
      actualizarUltimaSync(tabla, maxUpdate, connLocal);
      // Invalidar de forma thread-safe (sin consultas SQL) la caché de
      // conocimiento IA
      if (tabla == "ia_conocimiento") {
        AsistenteIA::invalidarCacheConocimiento();
      }
    }
    bajados += bajadosTabla;
  }
  qDebug() << "SyncManager: bajarCambios — bajados:" << bajados
           << "| borrados:" << borrados;
  return bajados;
}

void SyncManager::actualizarUltimaSync(const QString &tabla,
                                       const QDateTime &momento,
                                       const QString &connLocal) {
  QSqlQuery q(QSqlDatabase::database(connLocal));
  // Guardar siempre en UTC ('+00:00') para evitar desfases horarios entre
  // sesiones y bucles de re-descarga.
  QString sql =
      QString("UPDATE sync_control SET ultima_sync = '%1' WHERE tabla = '%2'")
          .arg(momento.toUTC().toString("yyyy-MM-dd HH:mm:ss"), tabla);
  q.exec(sql);
}

void SyncManager::cargarIdTiendaLocal(const QString &connLocal) {
  QString conn = connLocal.isEmpty() ? conf->getConexionLocal() : connLocal;
  QSqlDatabase db = QSqlDatabase::database(conn);
  if (!db.isOpen())
    return;

  QSqlQuery q(db);
  if (q.exec("SELECT id FROM tiendas WHERE local = 1 LIMIT 1") && q.first()) {
    m_idTiendaLocal = q.value(0).toInt();
    return;
  }

  const bool puedeRestaurarFlagLocal = (!conf || conf->esPuestoPrincipal());

  // Fallback 1: buscar por [Local] nombreTienda definido en tienda.ini
  QSettings s(Configuracion::rutaIniConexion(), QSettings::IniFormat);
  QString nombreIni = s.value("Local/nombreTienda", "").toString().trimmed();
  if (!nombreIni.isEmpty()) {
    QSqlQuery qNom(db);
    qNom.prepare("SELECT id FROM tiendas WHERE LOWER(TRIM(nombre)) = "
                 "LOWER(TRIM(?)) LIMIT 1");
    qNom.addBindValue(nombreIni);
    if (qNom.exec() && qNom.first()) {
      int idT = qNom.value(0).toInt();
      if (idT > 0) {
        m_idTiendaLocal = idT;
        if (puedeRestaurarFlagLocal) {
          SkipSyncGuard guard(conn);
          QSqlQuery qFix(db);
          qFix.prepare("UPDATE tiendas SET local = 1 WHERE id = ?");
          qFix.addBindValue(idT);
          qFix.exec();
          qWarning() << "SyncManager: restaurado local = 1 por nombreTienda ("
                     << nombreIni << ") para id_tienda =" << idT;
        }
        return;
      }
    }
  }

  // Fallback 2: detectar por IP local (Tailscale / LAN) y restaurar local = 1
  // automáticamente solo si estamos en el puesto principal.
  QSet<QString> ipsLocales;
  for (const QHostAddress &addr : QNetworkInterface::allAddresses()) {
    if (!addr.isLoopback()) {
      ipsLocales.insert(addr.toString().trimmed());
    }
  }
  if (!ipsLocales.isEmpty() && q.exec("SELECT id, ip FROM tiendas")) {
    while (q.next()) {
      int idT = q.value(0).toInt();
      QString ipT = q.value(1).toString().trimmed();
      if (idT > 0 && !ipT.isEmpty() && ipsLocales.contains(ipT)) {
        m_idTiendaLocal = idT;
        if (puedeRestaurarFlagLocal) {
          SkipSyncGuard guard(conn);
          QSqlQuery qFix(db);
          qFix.prepare("UPDATE tiendas SET local = 1 WHERE id = ?");
          qFix.addBindValue(idT);
          qFix.exec();
          qWarning() << "SyncManager: restaurado local = 1 por IP (" << ipT
                     << ") para id_tienda =" << idT;
        }
        return;
      }
    }
  }
}

QDateTime SyncManager::ultimaSync(const QString &tabla,
                                  const QString &connLocal,
                                  const QString &usuario) {
  QString connName = connLocal;
  QSqlDatabase db = QSqlDatabase::database(connName);
  QSqlQuery q(db);
  // Formatear explícitamente como cadena y construir el QDateTime en UTC
  // para evitar que Qt etiquete los dígitos UTC de la BD como Qt::LocalTime.
  QString sql = QString("SELECT DATE_FORMAT(ultima_sync, '%Y-%m-%d %H:%i:%s') "
                        "FROM sync_control WHERE tabla = '%1'")
                    .arg(tabla);
  if (!q.exec(sql)) {
    QString err =
        QString("Error en ultimaSync para %1 (conexión %2, abierta: %3): %4")
            .arg(tabla, connName, db.isOpen() ? "sí" : "no",
                 q.lastError().text());
    qWarning() << "SyncManager:" << err;
    registrarLog(connLocal, "SyncError", usuario, err);
  } else if (q.first()) {
    QDateTime dt =
        QDateTime::fromString(q.value(0).toString(), "yyyy-MM-dd HH:mm:ss");
    if (dt.isValid()) {
      dt.setTimeZone(QTimeZone::utc());
      return dt;
    }
  }
  QDateTime def =
      QDateTime::fromString("2000-01-01 00:00:00", "yyyy-MM-dd HH:mm:ss");
  def.setTimeZone(QTimeZone::utc());
  return def;
}

void SyncManager::sincronizarLotesInicial(const QString &connLocal,
                                          const QString &connNube,
                                          const QString &usuario) {
  QSqlDatabase dbLocal = QSqlDatabase::database(connLocal);
  QSqlDatabase dbNube = QSqlDatabase::database(connNube);

  if (!dbLocal.isOpen() || !dbNube.isOpen())
    return;

  if (m_idTiendaLocal <= 0) {
    cargarIdTiendaLocal(connLocal);
  }
  if (m_idTiendaLocal <= 0)
    return;

  // Comprobar si ya se realizó el volcado inicial de lotes y existen datos en
  // la nube. Los cambios posteriores de lotes (incluidas las ventas por TPV)
  // se sincronizan incrementalmente a través de sync_cola.
  QDateTime wmLotes = ultimaSync("lotes_inicial", connLocal, usuario);
  if (wmLotes.date().year() > 2000) {
    QSqlQuery qCheckNube(dbNube);
    qCheckNube.prepare(
        "SELECT COUNT(*) FROM `stock_tiendas_nube` WHERE `id_tienda` = ?");
    qCheckNube.addBindValue(m_idTiendaLocal.load());
    if (qCheckNube.exec() && qCheckNube.next() &&
        qCheckNube.value(0).toInt() > 0) {
      return;
    }
  }

  // Consultar el nombre de la tienda local
  QString nombreT = QString("Tienda %1").arg(m_idTiendaLocal.load());
  QSqlQuery qTienda(dbLocal);
  qTienda.prepare("SELECT nombre FROM tiendas WHERE id = ?");
  qTienda.addBindValue(m_idTiendaLocal.load());
  if (qTienda.exec() && qTienda.next()) {
    nombreT = qTienda.value(0).toString().trimmed();
  }

  // Ejecutar el volcado inicial dentro de una transacción en la nube para que
  // stock_tiendas_nube nunca quede vacía a mitad del proceso.
  dbNube.transaction();

  QSqlQuery qDel(dbNube);
  qDel.prepare("DELETE FROM `stock_tiendas_nube` WHERE `id_tienda` = ?");
  qDel.addBindValue(m_idTiendaLocal.load());
  if (!qDel.exec()) {
    dbNube.rollback();
    return;
  }

  QSqlQuery qL(dbLocal);
  bool okInsert = true;
  int count = 0;
  if (qL.exec("SELECT id, ean, lote, DATE_FORMAT(fecha, '%Y-%m-%d') as "
              "fecha_fmt, cantidad FROM lotes WHERE cantidad <> 0")) {
    QStringList rows;
    while (qL.next()) {
      int idLocal = qL.value("id").toInt();
      QString ean = escaparSql(qL.value("ean").toString());
      QString lote = escaparSql(qL.value("lote").toString());
      QString fecha = qL.value("fecha_fmt").toString();
      if (fecha.isEmpty())
        fecha = "2000-01-01";
      double cant = qL.value("cantidad").toDouble();

      rows.append(QString("(%1, %2, '%3', '%4', '%5', %6)")
                      .arg(m_idTiendaLocal.load())
                      .arg(idLocal)
                      .arg(ean, lote, fecha)
                      .arg(cant));

      if (rows.size() >= 500) {
        QSqlQuery ins(dbNube);
        if (!ins.exec(QString("INSERT INTO `stock_tiendas_nube` (`id_tienda`, "
                              "`id_local`, `cod`, `lote`, `fecha`, "
                              "`cantidad`) VALUES %1")
                          .arg(rows.join(",")))) {
          okInsert = false;
          break;
        }
        count += rows.size();
        rows.clear();
      }
    }
    if (okInsert && !rows.isEmpty()) {
      QSqlQuery ins(dbNube);
      if (!ins.exec(
              QString(
                  "INSERT INTO `stock_tiendas_nube` (`id_tienda`, "
                  "`id_local`, `cod`, `lote`, `fecha`, `cantidad`) VALUES %1")
                  .arg(rows.join(",")))) {
        okInsert = false;
      } else {
        count += rows.size();
      }
      rows.clear();
    }
  } else {
    okInsert = false;
  }

  if (okInsert && dbNube.commit()) {
    actualizarUltimaSync("lotes_inicial", QDateTime::currentDateTimeUtc(),
                         connLocal);
    qDebug() << "SyncManager: Volcado inicial de stock en nube completado para"
             << nombreT << "(ID" << m_idTiendaLocal << ") - Lotes:" << count;
  } else {
    dbNube.rollback();
    qWarning() << "SyncManager: Falló el volcado inicial de stock en nube para"
               << nombreT << "(rollback aplicado)";
  }
}

QString SyncManager::getPkTabla(const QString &tabla) const {
  // Para 'vales' se usa vale_uuid como clave de sincronización global
  // porque idvales es AUTO_INCREMENT local y puede colisionar entre tiendas.
  static const QMap<QString, QString> m = {
      {"articulos", "cod"},
      {"articulo_packs", "uuid"},
      {"clientes", "idCliente"},
      {"familias", "id"},
      {"fabricantes", "id"},
      {"proveedores", "idProveedor"},
      // Para 'codaux' se usa 'aux' como clave natural única global y evitar
      // colisiones de 'id'
      {"codaux", "aux"},
      {"fpago", "id"},
      {"impuestos", "tipoIva"},
      {"formatos", "idformato"},
      {"motivosEntrada", "idtiposEntrada"},
      {"tiendas", "id"},
      {"usuarios", "id"},
      {"permisos", "id"},
      {"promociones", "uuid"},
      {"promocion_articulos", "uuid"},
      {"promocion_tiendas", "uuid"},
      {"etiquetas_catalogo", "uuid"},
      {"etiqueta_alias", "uuid"},
      {"articulo_etiquetas", "uuid"},
      {"vales", "vale_uuid"},
      {"tickets", "ticket"},
      {"ticketss", "ticket"},
      {"lineasticket", "id"},
      {"arqueos", "id"},
      {"pedidos", "id"},
      {"lineaspedido", "id"},
      {"facturas", "id"},
      {"albaranes", "id"},
      {"salidaGenero", "id"},
      {"entradasSalidas", "identradasSalidas"},
      {"lotes", "id"},
      {"ia_config", "id"},
      {"ia_conocimiento", "id"},
      {"ia_logs_peticiones", "id"},
      {"historico_stock", "id"}};
  return m.value(tabla, "");
}

void SyncManager::prepararTablasRemotas() {
  if (!m_hayConexion)
    return;

  const QString connLocal = conf->getConexionLocal();
  QSqlDatabase dbLocal = QSqlDatabase::database(connLocal);
  QSqlDatabase dbNube = QSqlDatabase::database(CONEXION_NUBE);
  QSqlQuery qN(dbNube);
  QSqlQuery qL(dbLocal);

  for (const QString &tabla : TABLAS_MAESTRAS) {
    // 0. Asegurar que la tabla existe en la nube (copiando esquema local si
    // falta)
    qN.exec(QString("SHOW TABLES LIKE '%1'").arg(tabla));
    if (!qN.next()) {
      qDebug() << "SyncManager: La tabla" << tabla
               << "no existe en la nube. Intentando crearla...";
      if (qL.exec(QString("SHOW CREATE TABLE `%1`").arg(tabla)) && qL.next()) {
        QString createSql = qL.value(1).toString();
        // Ejecutamos el CREATE TABLE tal cual viene del local
        if (qN.exec(createSql)) {
          qDebug() << "SyncManager: Tabla" << tabla
                   << "creada con éxito en la nube.";
        } else {
          QString err = QString("Error al crear tabla %1 en la nube: %2")
                            .arg(tabla, qN.lastError().text());
          qWarning() << "SyncManager:" << err;
          registrarLog(connLocal, "SyncError", conf->getUsuario(), err);
          continue; // No podemos seguir con esta tabla si no se pudo crear
        }
      } else {
        qWarning()
            << "SyncManager: No se pudo obtener el esquema local para la tabla"
            << tabla;
        continue;
      }
    }

    // 1. Asegurar columnas de sincronización (por si acaso la tabla ya existía
    // pero era antigua)
    qN.exec(QString("ALTER TABLE `%1` ADD COLUMN IF NOT EXISTS "
                    "id_tienda_origen INT DEFAULT NULL")
                .arg(tabla));
    qN.exec(
        QString(
            "ALTER TABLE `%1` ADD COLUMN IF NOT EXISTS updated_at TIMESTAMP "
            "DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP")
            .arg(tabla));

    // 2. Asegurar Clave Primaria en la nube si falta
    QString pk = getPkTabla(tabla);
    if (!pk.isEmpty() && pk != "vale_uuid" &&
        pk != "aux") { // vale_uuid y aux (codaux) se gestionan como UNIQUE
                       // INDEX aparte
      qN.exec(
          QString(
              "SELECT COUNT(*) FROM information_schema.statistics "
              "WHERE table_schema = (SELECT DATABASE()) AND table_name = '%1' "
              "AND index_name = 'PRIMARY'")
              .arg(tabla));
      if (qN.next() && qN.value(0).toInt() == 0) {
        qDebug() << "SyncManager: Añadiendo PK faltante a" << tabla
                 << "en la nube";
        if (!qN.exec(QString("ALTER TABLE `%1` ADD PRIMARY KEY (`%2`)")
                         .arg(tabla, pk))) {
          QString err = QString("Error al añadir PK a %1 en la nube: %2")
                            .arg(tabla, qN.lastError().text());
          qWarning() << "SyncManager:" << err;
          registrarLog(connLocal, "SyncError", conf->getUsuario(), err);
        }
      }
    }

    // 3. Comprobar por nombre de índice exacto para evitar duplicados.
    // Buscar por index_name (no por column_name) evita confundirse con
    // PRIMARY KEY u otros índices que incluyan la columna updated_at.
    qN.exec(
        QString(
            "SELECT COUNT(*) FROM information_schema.statistics "
            "WHERE table_schema = (SELECT DATABASE()) AND table_name = '%1' "
            "AND index_name = 'idx_%1_updated'")
            .arg(tabla));
    if (qN.next() && qN.value(0).toInt() == 0) {
      qN.exec(QString("ALTER TABLE `%1` ADD INDEX idx_%1_updated (updated_at)")
                  .arg(tabla));
    }
  }

  // Asegurar columna es_pack en tabla remota articulos para compatibilidad con BD nube previa
  qN.exec("ALTER TABLE `articulos` ADD COLUMN IF NOT EXISTS "
          "`es_pack` TINYINT(1) NOT NULL DEFAULT 0");

  // Asegurar columnas de límite global de usos/unidades en promociones remotas
  qN.exec("ALTER TABLE `promociones` ADD COLUMN IF NOT EXISTS "
          "`limite_unidades` INT NOT NULL DEFAULT 0");
  qN.exec("ALTER TABLE `promociones` ADD COLUMN IF NOT EXISTS "
          "`unidades_usadas` INT NOT NULL DEFAULT 0");

  // Unificar colación de tablas maestras de promociones y packs en la nube a
  // utf8mb4_unicode_ci para evitar ERROR 1267 en JOINs con articulos/tiendas.
  {
    const QStringList tablasColacionNube = {
        "articulo_packs", "promociones", "promocion_articulos",
        "promocion_tiendas", "etiquetas_catalogo", "etiqueta_alias",
        "articulo_etiquetas"};
    for (const QString &t : tablasColacionNube) {
      QSqlQuery qColN(dbNube);
      qColN.prepare("SELECT TABLE_COLLATION FROM information_schema.TABLES "
                    "WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = ?");
      qColN.addBindValue(t);
      if (qColN.exec() && qColN.next() &&
          qColN.value(0).toString() != QLatin1String("utf8mb4_unicode_ci")) {
        qN.exec(QString("ALTER TABLE `%1` CONVERT TO CHARACTER SET utf8mb4 "
                        "COLLATE utf8mb4_unicode_ci")
                    .arg(t));
      }
    }
  }

  // Migración vale_uuid en la nube (caso especial para vales)
  qN.exec("ALTER TABLE `vales` ADD COLUMN IF NOT EXISTS "
          "vale_uuid CHAR(36) NOT NULL DEFAULT ''");
  qN.exec("UPDATE vales SET vale_uuid = UUID() WHERE vale_uuid = '' OR "
          "vale_uuid IS NULL");
  qN.exec("SELECT COUNT(*) FROM information_schema.statistics "
          "WHERE table_schema = DATABASE() AND table_name = 'vales' "
          "AND index_name = 'uq_vale_uuid'");
  if (qN.next() && qN.value(0).toInt() == 0)
    qN.exec("ALTER TABLE vales ADD UNIQUE INDEX uq_vale_uuid (vale_uuid)");

  // Migración de codaux en la nube: id AUTO_INCREMENT y clave única global en
  // 'aux'
  qN.exec("ALTER TABLE `codaux` MODIFY COLUMN `id` INT(11) NOT NULL "
          "AUTO_INCREMENT");
  qN.exec("UPDATE `codaux` SET `cod` = TRIM(`cod`), `aux` = TRIM(`aux`) "
          "WHERE `cod` != TRIM(`cod`) OR `aux` != TRIM(`aux`)");
  qN.exec("DELETE c1 FROM `codaux` c1 "
          "INNER JOIN `codaux` c2 ON c1.`aux` = c2.`aux` "
          "AND (COALESCE(c1.`updated_at`, '1970-01-01 00:00:00') < "
          "COALESCE(c2.`updated_at`, '1970-01-01 00:00:00') "
          "OR (COALESCE(c1.`updated_at`, '1970-01-01 00:00:00') = "
          "COALESCE(c2.`updated_at`, '1970-01-01 00:00:00') "
          "AND c1.`id` < c2.`id`))");
  qN.exec("SELECT COUNT(*) FROM information_schema.statistics "
          "WHERE table_schema = DATABASE() AND table_name = 'codaux' "
          "AND index_name = 'uq_codaux_aux'");
  if (qN.next() && qN.value(0).toInt() == 0) {
    qN.exec("ALTER TABLE `codaux` ADD UNIQUE INDEX `uq_codaux_aux` (`aux`)");
  }
  qN.exec("SELECT COUNT(*) FROM information_schema.statistics "
          "WHERE table_schema = DATABASE() AND table_name = 'codaux' "
          "AND index_name = 'idx_codaux_cod'");
  if (qN.next() && qN.value(0).toInt() == 0) {
    qN.exec("ALTER TABLE `codaux` ADD INDEX `idx_codaux_cod` (`cod`)");
  }

  // SEC-02: Asegurar columna salt y ampliar el tamaño de la clave en la tabla
  // usuarios de la nube Esto evita que los hashes SHA-256 se trunquen o que
  // falle la inserción de salt en la nube.
  qN.exec("ALTER TABLE `usuarios` ADD COLUMN IF NOT EXISTS `salt` VARCHAR(64) "
          "DEFAULT NULL");
  qN.exec("ALTER TABLE `usuarios` MODIFY COLUMN `clave` VARCHAR(64) NOT NULL");

  // Asegurar columnas de tienda online (WooCommerce) en articulos y familias de la nube
  baseDatos::asegurarColumnasOnlineArticulos(dbNube);
  baseDatos::asegurarColumnasOnlineFamilias(dbNube);
  // Asegurar tablas del sistema de etiquetas de catálogo (nube)
  baseDatos::asegurarTablasEtiquetasCatalogo(dbNube);
  // Asegurar esquema ampliado y columnas de tienda online (WooCommerce) en clientes de la nube
  baseDatos::asegurarColumnasOnlineClientes(dbNube);
  // Asegurar tabla de pedidos online importados en la nube
  baseDatos::asegurarTablaPedidosWoo(dbNube);
  // Migrar de forma segura e idempotente tipos de datos (DECIMAL), longitudes e índices duplicados en la nube
  baseDatos::asegurarTiposDatosYLongitudes(dbNube);

  // ── Tablas de sincronización en la nube ────────────────────────────────
  // sync_unificaciones: recibe las fusiones de maestros de cualquier tienda.
  qN.exec("CREATE TABLE IF NOT EXISTS sync_unificaciones ("
          "  id          BIGINT UNSIGNED AUTO_INCREMENT PRIMARY KEY,"
          "  tabla       VARCHAR(64)  NOT NULL,"
          "  id_perdedor VARCHAR(64)  NOT NULL,"
          "  id_ganador  VARCHAR(64)  NOT NULL,"
          "  subido      TINYINT(1)   NOT NULL DEFAULT 0,"
          "  fecha       DATETIME     NOT NULL DEFAULT CURRENT_TIMESTAMP,"
          "  UNIQUE KEY uq_unif (tabla, id_perdedor)"
          ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4");

  // sync_borrados: tombstones que permiten propagar los borrados a otras
  // tiendas.
  qN.exec("CREATE TABLE IF NOT EXISTS sync_borrados ("
          "  id          BIGINT UNSIGNED AUTO_INCREMENT PRIMARY KEY,"
          "  tabla       VARCHAR(64)  NOT NULL,"
          "  id_registro VARCHAR(64)  NOT NULL,"
          "  fecha       DATETIME     NOT NULL DEFAULT CURRENT_TIMESTAMP,"
          "  UNIQUE KEY uq_borrado (tabla, id_registro)"
          ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4");

  // Watermarks para la descarga de tombstones.
  QSqlQuery qControl(dbNube);
  qControl.exec(
      "CREATE TABLE IF NOT EXISTS sync_control ("
      "  tabla       VARCHAR(64) PRIMARY KEY,"
      "  ultima_sync DATETIME    NOT NULL DEFAULT '2000-01-01 00:00:00'"
      ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4");
  qControl.prepare("INSERT IGNORE INTO sync_control (tabla) VALUES (?)");
  qControl.addBindValue("sync_borrados");
  qControl.exec();

  // Triggers de borrado en la nube: cada DELETE en una tabla maestra deja un
  // tombstone que las demás tiendas bajarán en su siguiente sincronización.
  for (const QString &tabla : TABLAS_MAESTRAS) {
    QString pk = getPkTabla(tabla);
    if (pk.isEmpty())
      continue;
    QString nombreTrigger = QString("sync_borrados_%1").arg(tabla);
    qN.exec(QString("DROP TRIGGER IF EXISTS %1").arg(nombreTrigger));
    QString exprId = (tabla == "permisos")
                         ? QString("CONCAT(OLD.`rol`, ':', OLD.`clave`)")
                         : QString("OLD.`%1`").arg(pk);
    QString sql = QString("CREATE TRIGGER %1 AFTER DELETE ON `%2` FOR EACH ROW "
                          "INSERT INTO sync_borrados (tabla, id_registro) "
                          "VALUES ('%2', %3) "
                          "ON DUPLICATE KEY UPDATE fecha = CURRENT_TIMESTAMP")
                      .arg(nombreTrigger, tabla, exprId);
    if (!qN.exec(sql)) {
      QString err =
          QString("Error creando trigger de borrados para %1 en la nube: %2")
              .arg(tabla, qN.lastError().text());
      qWarning() << "SyncManager:" << err;
      registrarLog(connLocal, "SyncError", conf->getUsuario(), err);
    }
  }
}

void SyncManager::resincronizarTodoElStockNube() {
  if (!QSqlDatabase::contains(CONEXION_NUBE))
    return;
  QSqlDatabase dbNube = QSqlDatabase::database(CONEXION_NUBE);
  if (!dbNube.isOpen())
    return;

  QSqlDatabase dbLocal = QSqlDatabase::database(conf->getConexionLocal());
  if (!dbLocal.isOpen())
    return;

  // 1. Obtener todas las tiendas reales de la tabla 'tiendas'
  QList<int> idsValidos;
  QMap<int, QString> tiendas;
  QSqlQuery qT(dbLocal);
  if (qT.exec("SELECT id, nombre FROM tiendas")) {
    while (qT.next()) {
      int id = qT.value(0).toInt();
      QString nombre = qT.value(1).toString().trimmed();
      idsValidos << id;
      tiendas[id] = nombre;
    }
  }

  // 2. Limpiar registros espurios en stock_tiendas_nube (ej. id_tienda = 0 o
  // tiendas eliminadas)
  if (!idsValidos.isEmpty()) {
    QStringList idStrs;
    for (int id : idsValidos)
      idStrs << QString::number(id);
    QSqlQuery qClean(dbNube);
    qClean.exec(QString("DELETE FROM stock_tiendas_nube WHERE id_tienda NOT IN "
                        "(%1) OR id_tienda = 0")
                    .arg(idStrs.join(",")));
  } else {
    QSqlQuery qClean(dbNube);
    qClean.exec("DELETE FROM stock_tiendas_nube WHERE id_tienda = 0");
  }

  int idTiendaLocal = 1;
  QSqlQuery qLoc(dbLocal);
  if (qLoc.exec("SELECT id FROM tiendas WHERE local = 1 LIMIT 1") &&
      qLoc.first()) {
    idTiendaLocal = qLoc.value(0).toInt();
  }

  // 3. Volcar y sincronizar el stock de cada tienda conectada
  for (auto it = tiendas.begin(); it != tiendas.end(); ++it) {
    int idT = it.key();
    QString nombreT = it.value();

    QSqlDatabase dbTienda;
    if (idT == idTiendaLocal) {
      dbTienda = dbLocal;
    } else if (QSqlDatabase::contains(nombreT) &&
               QSqlDatabase::database(nombreT).isOpen()) {
      dbTienda = QSqlDatabase::database(nombreT);
    }

    if (dbTienda.isOpen()) {
      // Ejecutar el reemplazo de stock de la tienda bajo transacción en la nube
      dbNube.transaction();
      bool okTienda = true;

      // Borrar stock anterior de esta tienda en la nube
      QSqlQuery qDel(dbNube);
      qDel.prepare("DELETE FROM stock_tiendas_nube WHERE id_tienda = ?");
      qDel.addBindValue(idT);
      if (!qDel.exec()) {
        dbNube.rollback();
        continue;
      }

      // Insertar lotes reales de esta tienda
      QSqlQuery qL(dbTienda);
      int count = 0;
      if (qL.exec("SELECT id, ean, lote, DATE_FORMAT(fecha, '%Y-%m-%d') as "
                  "fecha_fmt, cantidad FROM lotes WHERE cantidad <> 0")) {
        QStringList rows;
        while (qL.next()) {
          int idLocal = qL.value("id").toInt();
          QString ean = escaparSql(qL.value("ean").toString());
          QString lote = escaparSql(qL.value("lote").toString());
          QString fecha = qL.value("fecha_fmt").toString();
          if (fecha.isEmpty())
            fecha = "2000-01-01";
          double cant = qL.value("cantidad").toDouble();

          rows.append(QString("(%1, %2, '%3', '%4', '%5', %6)")
                          .arg(idT)
                          .arg(idLocal)
                          .arg(ean, lote, fecha)
                          .arg(cant));

          if (rows.size() >= 500) {
            QSqlQuery ins(dbNube);
            if (!ins.exec(
                    QString("INSERT INTO stock_tiendas_nube (id_tienda, "
                            "id_local, cod, lote, fecha, cantidad) VALUES %1")
                        .arg(rows.join(",")))) {
              okTienda = false;
              break;
            }
            count += rows.size();
            rows.clear();
          }
        }
        if (okTienda && !rows.isEmpty()) {
          QSqlQuery ins(dbNube);
          if (!ins.exec(
                  QString("INSERT INTO stock_tiendas_nube (id_tienda, "
                          "id_local, cod, lote, fecha, cantidad) VALUES %1")
                      .arg(rows.join(",")))) {
            okTienda = false;
          } else {
            count += rows.size();
          }
          rows.clear();
        }
      } else {
        okTienda = false;
      }

      if (okTienda && dbNube.commit()) {
        qDebug() << "SyncManager: Resincronizado stock en nube para tienda"
                 << nombreT << "(ID" << idT << ") ->" << count << "lotes";
      } else {
        dbNube.rollback();
      }
    }
  }
}

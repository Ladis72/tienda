#include "base_datos.h"
#include <QMutex>
#include <QMutexLocker>
#include "hashutil.h"
#include "qprocess.h"
#include "skip_sync_guard.h"
#include "syncmanager.h"
#include <QApplication>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDate>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostInfo>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSet>
#include <QSettings>
#include <QThread>
#include <QUrl>
#include <QUuid>

// Helpers de validación de identificadores SQL para evitar inyección en
// consultas dinámicas sobre tablas o columnas.
static bool esIdentificadorSqlValido(const QString &id) {
  static const QRegularExpression reId("^[A-Za-z_][A-Za-z0-9_]*$");
  return reId.match(id).hasMatch();
}

static bool esTablaTicketsValida(const QString &tabla) {
  static const QStringList tablasPermitidas = {"tickets", "ticketss"};
  return tablasPermitidas.contains(tabla);
}

baseDatos::baseDatos() {}

bool baseDatos::conectar(QString host, QString puerto, QString baseDatos,
                         QString usuario, QString clave) {
  const QString conn = (conf && !conf->getConexionLocal().isEmpty())
                           ? conf->getConexionLocal()
                           : QStringLiteral("DB");
  QSqlDatabase db;
  if (QSqlDatabase::contains(conn)) {
    db = QSqlDatabase::database(conn);
    if (db.isOpen()) {
      db.close();
    }
  } else {
    db = QSqlDatabase::addDatabase("QMYSQL", conn);
  }
  db.setConnectOptions("MYSQL_OPT_CONNECT_TIMEOUT=3");
  db.setHostName(host);
  db.setDatabaseName(baseDatos);
  db.setUserName(usuario);
  db.setPassword(clave);
  db.setPort(puerto.toInt());
  if (!db.open()) {
    QMessageBox mensaje;
    mensaje.setText("No se puede continuar. " + db.lastError().text());
    mensaje.setWindowTitle("Error");
    mensaje.exec();
    return false;
  }

  // Forzar zona horaria UTC para que updated_at (TIMESTAMP) se interprete de
  // forma consistente con la nube en la resolución de conflictos de sync.
  // Solo afecta a columnas TIMESTAMP (updated_at es interna de sync); las
  // columnas DATETIME/DATE del resto de la aplicación no se ven alteradas.
  QSqlQuery qUtc(db);
  qUtc.exec("SET time_zone = '+00:00'");

  // Asegurar de forma eficiente que las columnas de notas existen en albaranes_tmp y pedidos
  QSqlQuery checkQuery(db);
  
  // Comprobar si existe la columna en 'albaranes_tmp'
  checkQuery.prepare("SELECT COUNT(*) FROM information_schema.columns "
                     "WHERE table_schema = DATABASE() AND table_name = 'albaranes_tmp' AND column_name = 'notas'");
  if (checkQuery.exec() && checkQuery.next() && checkQuery.value(0).toInt() == 0) {
      QSqlQuery queryAlter(db);
      queryAlter.exec("ALTER TABLE albaranes_tmp ADD COLUMN notas TEXT NULL");
  }

  // Comprobar si existe la columna en 'pedidos'
  checkQuery.prepare("SELECT COUNT(*) FROM information_schema.columns "
                     "WHERE table_schema = DATABASE() AND table_name = 'pedidos' AND column_name = 'notas'");
  if (checkQuery.exec() && checkQuery.next() && checkQuery.value(0).toInt() == 0) {
      QSqlQuery queryAlter(db);
      queryAlter.exec("ALTER TABLE pedidos ADD COLUMN notas TEXT NULL");
  }

  // Asegurar las columnas para la tienda online (WooCommerce) en 'articulos' y 'familias'
  asegurarColumnasOnlineArticulos(db);
  asegurarColumnasOnlineFamilias(db);
  // Asegurar tablas del sistema de etiquetas de catálogo y anti-duplicados
  asegurarTablasEtiquetasCatalogo(db);
  // Asegurar esquema ampliado y columnas de tienda online (WooCommerce) en 'clientes'
  asegurarColumnasOnlineClientes(db);
  // Asegurar tabla de control de pedidos online importados
  asegurarTablaPedidosWoo(db);
  // Migrar de forma idempotente tipos de datos (DECIMAL), longitudes y PK/índices duplicados
  asegurarTiposDatosYLongitudes(db);

  return true;
}

void baseDatos::asegurarColumnasOnlineArticulos(QSqlDatabase db) {
  if (!db.isValid() || !db.isOpen())
    return;

  // Consultar de una sola vez las columnas existentes en `articulos`
  QSet<QString> existentes;
  QSqlQuery qCols(db);
  if (qCols.exec("SELECT COLUMN_NAME FROM information_schema.columns "
                 "WHERE table_schema = DATABASE() AND table_name = 'articulos'")) {
    while (qCols.next()) {
      existentes.insert(qCols.value(0).toString().toLower());
    }
  } else {
    qWarning() << "No se pudieron consultar columnas de articulos:"
               << qCols.lastError().text();
    return;
  }

  // Definición ordenada de columnas nuevas para tienda online (WooCommerce)
  struct ColumnaOnlineDef {
    const char *nombre;
    const char *definicionSql;
  };
  static const ColumnaOnlineDef columnas[] = {
      {"disponible_online", "TINYINT(1) NOT NULL DEFAULT 0"},
      {"descuento_online", "DECIMAL(5,2) NOT NULL DEFAULT 0.00"},
      {"precio_online", "DECIMAL(10,2) DEFAULT NULL"},
      {"nombre_online", "VARCHAR(255) DEFAULT NULL"},
      {"descripcion_online", "TEXT DEFAULT NULL"},
      {"peso_gramos", "INT(11) NOT NULL DEFAULT 0"},
      {"stock_minimo_online", "INT(11) NOT NULL DEFAULT 0"},
      {"fecha_inicio_oferta", "DATE DEFAULT NULL"},
      {"fecha_fin_oferta", "DATE DEFAULT NULL"},
      {"destacado_online", "TINYINT(1) NOT NULL DEFAULT 0"},
      {"solo_recogida_tienda", "TINYINT(1) NOT NULL DEFAULT 0"},
      {"envio_frio", "TINYINT(1) NOT NULL DEFAULT 0"},
      {"permitir_sin_stock", "TINYINT(1) NOT NULL DEFAULT 0"},
      {"wc_product_id", "INT(11) DEFAULT NULL"},
      {"wc_media_id", "INT(11) DEFAULT NULL"},
      {"wc_media_hash", "VARCHAR(64) DEFAULT NULL"},
  };

  for (const auto &col : columnas) {
    if (!existentes.contains(QString::fromLatin1(col.nombre))) {
      QSqlQuery qAlter(db);
      const QString sql = QString("ALTER TABLE `articulos` ADD COLUMN `%1` %2")
                              .arg(QString::fromLatin1(col.nombre),
                                   QString::fromLatin1(col.definicionSql));
      if (!qAlter.exec(sql)) {
        qWarning() << "Error añadiendo columna online" << col.nombre
                   << "en articulos:" << qAlter.lastError().text();
      }
    }
  }

  // Asegurar que articulos.descripcion admita hasta 255 caracteres (antes CHAR(90))
  // para títulos largos sin truncado en el TPV ni en la sincronización web.
  QSqlQuery qDesc(db);
  if (qDesc.exec("SELECT LOWER(data_type), COALESCE(character_maximum_length, 0) "
                 "FROM information_schema.columns "
                 "WHERE table_schema = DATABASE() AND table_name = 'articulos' "
                 "AND column_name = 'descripcion'") &&
      qDesc.next()) {
    const QString tipoDesc = qDesc.value(0).toString();
    const int longDesc = qDesc.value(1).toInt();
    if (tipoDesc != QLatin1String("varchar") || longDesc < 255) {
      QSqlQuery qModDesc(db);
      if (!qModDesc.exec("ALTER TABLE `articulos` MODIFY COLUMN `descripcion` VARCHAR(255) DEFAULT NULL")) {
        qWarning() << "Error ampliando articulos.descripcion a VARCHAR(255):"
                   << qModDesc.lastError().text();
      }
    }
  }

  // Asegurar índice en wc_product_id para búsquedas rápidas de enlace WooCommerce
  QSqlQuery qIdx(db);
  if (qIdx.exec("SELECT COUNT(*) FROM information_schema.statistics "
                "WHERE table_schema = DATABASE() AND table_name = 'articulos' "
                "AND index_name = 'idx_articulos_wc_product_id'") &&
      qIdx.next() && qIdx.value(0).toInt() == 0) {
    QSqlQuery qAddIdx(db);
    if (!qAddIdx.exec("ALTER TABLE `articulos` ADD INDEX `idx_articulos_wc_product_id` (`wc_product_id`)")) {
      qWarning() << "Error creando índice idx_articulos_wc_product_id en articulos:"
                 << qAddIdx.lastError().text();
    }
  }
}

void baseDatos::asegurarColumnasOnlineFamilias(QSqlDatabase db) {
  if (!db.isValid() || !db.isOpen())
    return;

  QSqlQuery qCol(db);
  if (qCol.exec("SELECT COUNT(*) FROM information_schema.columns "
                "WHERE table_schema = DATABASE() AND table_name = 'familias' "
                "AND column_name = 'wc_category_id'") &&
      qCol.next() && qCol.value(0).toInt() == 0) {
    QSqlQuery qAlter(db);
    if (!qAlter.exec("ALTER TABLE `familias` ADD COLUMN `wc_category_id` INT(11) DEFAULT NULL")) {
      qWarning() << "Error añadiendo columna wc_category_id en familias:"
                 << qAlter.lastError().text();
    }
  }

  QSqlQuery qIdx(db);
  if (qIdx.exec("SELECT COUNT(*) FROM information_schema.statistics "
                "WHERE table_schema = DATABASE() AND table_name = 'familias' "
                "AND index_name = 'idx_familias_wc_category_id'") &&
      qIdx.next() && qIdx.value(0).toInt() == 0) {
    QSqlQuery qAddIdx(db);
    if (!qAddIdx.exec("ALTER TABLE `familias` ADD INDEX `idx_familias_wc_category_id` (`wc_category_id`)")) {
      qWarning() << "Error creando índice idx_familias_wc_category_id en familias:"
                 << qAddIdx.lastError().text();
    }
  }
}

void baseDatos::asegurarTablasEtiquetasCatalogo(QSqlDatabase db) {
  if (!db.isValid() || !db.isOpen())
    return;

  QSqlQuery q(db);
  // 1. Maestro de etiquetas de catálogo (independiente de `etiquetas` de códigos de barras)
  if (!q.exec(
          "CREATE TABLE IF NOT EXISTS `etiquetas_catalogo` ("
          "  `id` INT(11) NOT NULL AUTO_INCREMENT,"
          "  `uuid` VARCHAR(36) NOT NULL,"
          "  `nombre` VARCHAR(100) NOT NULL,"
          "  `slug` VARCHAR(120) NOT NULL,"
          "  `clave_canonica` VARCHAR(120) NOT NULL,"
          "  `grupo` VARCHAR(60) NOT NULL DEFAULT 'General',"
          "  `color_hex` VARCHAR(7) NOT NULL DEFAULT '#1976d2',"
          "  `visible_web` TINYINT(1) NOT NULL DEFAULT 1,"
          "  `wc_tag_id` INT(11) DEFAULT NULL,"
          "  `activo` TINYINT(1) NOT NULL DEFAULT 1,"
          "  `id_tienda_origen` INT(11) NOT NULL DEFAULT 0,"
          "  `updated_at` TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,"
          "  PRIMARY KEY (`id`),"
          "  UNIQUE KEY `uk_etcat_uuid` (`uuid`),"
          "  UNIQUE KEY `uk_etcat_clave` (`clave_canonica`),"
          "  UNIQUE KEY `uk_etcat_slug` (`slug`),"
          "  KEY `idx_etcat_wc_tag_id` (`wc_tag_id`),"
          "  KEY `idx_etcat_grupo` (`grupo`),"
          "  KEY `idx_etcat_activo` (`activo`),"
          "  KEY `idx_etcat_updated_at` (`updated_at`)"
          ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci")) {
    qWarning() << "Error creando tabla etiquetas_catalogo:"
               << q.lastError().text();
  }

  // 2. Alias / sinónimos normalizados para impedir duplicados semánticos o tipográficos
  if (!q.exec(
          "CREATE TABLE IF NOT EXISTS `etiqueta_alias` ("
          "  `id` INT(11) NOT NULL AUTO_INCREMENT,"
          "  `uuid` VARCHAR(36) NOT NULL,"
          "  `etiqueta_uuid` VARCHAR(36) NOT NULL,"
          "  `alias` VARCHAR(100) NOT NULL,"
          "  `alias_canonico` VARCHAR(120) NOT NULL,"
          "  `activo` TINYINT(1) NOT NULL DEFAULT 1,"
          "  `id_tienda_origen` INT(11) NOT NULL DEFAULT 0,"
          "  `updated_at` TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,"
          "  PRIMARY KEY (`id`),"
          "  UNIQUE KEY `uk_etalias_uuid` (`uuid`),"
          "  UNIQUE KEY `uk_etalias_canonico` (`alias_canonico`),"
          "  KEY `idx_etalias_etiqueta_uuid` (`etiqueta_uuid`),"
          "  KEY `idx_etalias_activo` (`activo`),"
          "  KEY `idx_etalias_updated_at` (`updated_at`)"
          ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci")) {
    qWarning() << "Error creando tabla etiqueta_alias:"
               << q.lastError().text();
  }

  // 3. Relación N:M entre artículos y etiquetas de catálogo
  if (!q.exec(
          "CREATE TABLE IF NOT EXISTS `articulo_etiquetas` ("
          "  `id` INT(11) NOT NULL AUTO_INCREMENT,"
          "  `uuid` VARCHAR(36) NOT NULL,"
          "  `cod` VARCHAR(15) NOT NULL,"
          "  `etiqueta_uuid` VARCHAR(36) NOT NULL,"
          "  `activo` TINYINT(1) NOT NULL DEFAULT 1,"
          "  `id_tienda_origen` INT(11) NOT NULL DEFAULT 0,"
          "  `updated_at` TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,"
          "  PRIMARY KEY (`id`),"
          "  UNIQUE KEY `uk_artet_uuid` (`uuid`),"
          "  UNIQUE KEY `uk_artet_cod_etiqueta` (`cod`, `etiqueta_uuid`),"
          "  KEY `idx_artet_cod` (`cod`),"
          "  KEY `idx_artet_etiqueta_uuid` (`etiqueta_uuid`),"
          "  KEY `idx_artet_activo` (`activo`),"
          "  KEY `idx_artet_updated_at` (`updated_at`)"
          ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci")) {
    qWarning() << "Error creando tabla articulo_etiquetas:"
               << q.lastError().text();
  }
}

QStringList baseDatos::verificarEsquemaCatalogoOnline(QSqlDatabase db) {
  QStringList discrepancias;
  if (!db.isValid() || !db.isOpen()) {
    discrepancias << QStringLiteral("Conexión de base de datos no disponible.");
    return discrepancias;
  }

  auto existeCol = [&db](const QString &tabla, const QString &col) {
    QSqlQuery q(db);
    q.prepare("SELECT COUNT(*) FROM information_schema.columns "
              "WHERE table_schema = DATABASE() AND table_name = ? AND column_name = ?");
    q.addBindValue(tabla);
    q.addBindValue(col);
    return (q.exec() && q.next() && q.value(0).toInt() > 0);
  };
  auto existeIdx = [&db](const QString &tabla, const QString &idx) {
    QSqlQuery q(db);
    q.prepare("SELECT COUNT(*) FROM information_schema.statistics "
              "WHERE table_schema = DATABASE() AND table_name = ? AND index_name = ?");
    q.addBindValue(tabla);
    q.addBindValue(idx);
    return (q.exec() && q.next() && q.value(0).toInt() > 0);
  };

  if (!existeCol(QStringLiteral("articulos"), QStringLiteral("wc_product_id")))
    discrepancias << QStringLiteral("Falta columna 'articulos.wc_product_id'");
  if (!existeCol(QStringLiteral("articulos"), QStringLiteral("wc_media_id")))
    discrepancias << QStringLiteral("Falta columna 'articulos.wc_media_id'");
  if (!existeCol(QStringLiteral("articulos"), QStringLiteral("wc_media_hash")))
    discrepancias << QStringLiteral("Falta columna 'articulos.wc_media_hash'");
  {
    QSqlQuery qDesc(db);
    if (qDesc.exec("SELECT LOWER(data_type), COALESCE(character_maximum_length, 0) "
                   "FROM information_schema.columns "
                   "WHERE table_schema = DATABASE() AND table_name = 'articulos' "
                   "AND column_name = 'descripcion'") &&
        qDesc.next()) {
      const QString tipoDesc = qDesc.value(0).toString();
      const int longDesc = qDesc.value(1).toInt();
      if (tipoDesc != QLatin1String("varchar") || longDesc < 255) {
        discrepancias << QStringLiteral(
            "La columna 'articulos.descripcion' es %1(%2); se recomienda VARCHAR(255)")
                             .arg(tipoDesc.toUpper())
                             .arg(longDesc);
      }
    }
  }
  if (!existeIdx(QStringLiteral("articulos"), QStringLiteral("idx_articulos_wc_product_id")))
    discrepancias << QStringLiteral("Falta índice 'idx_articulos_wc_product_id' en articulos");
  if (!existeCol(QStringLiteral("familias"), QStringLiteral("wc_category_id")))
    discrepancias << QStringLiteral("Falta columna 'familias.wc_category_id'");
  if (!existeIdx(QStringLiteral("familias"), QStringLiteral("idx_familias_wc_category_id")))
    discrepancias << QStringLiteral("Falta índice 'idx_familias_wc_category_id' en familias");

  QSqlQuery qTab(db);
  qTab.prepare("SELECT COUNT(*) FROM information_schema.tables "
               "WHERE table_schema = DATABASE() AND table_name = 'wc_pedidos_importados'");
  if (!qTab.exec() || !qTab.next() || qTab.value(0).toInt() == 0)
    discrepancias << QStringLiteral("Falta tabla 'wc_pedidos_importados'");

  return discrepancias;
}

namespace {

struct InfoColumnaEsquema {
  QString tipo;             // En minúsculas: varchar, char, decimal, float, double, text...
  qint64 maxLen = 0;        // character_maximum_length
  int precision = 0;        // numeric_precision
  int escala = 0;           // numeric_scale
  QString colDefault;       // column_default (si no es NULL)
  bool tieneDefault = false;
};

struct ReglaColumnaEsquema {
  const char *tabla;
  const char *columna;
  const char *tipoEsperado; // "varchar", "decimal"
  int longitudMin = 0;      // Para varchar
  int precisionEsp = 0;     // Para decimal
  int escalaEsp = 0;        // Para decimal
  const char *defaultProhibido; // nullptr si no aplica (ej. "\"\"" para arqueos.usuario)
  const char *alterSql;     // Sentencia ALTER TABLE completa
};

/// @brief Lista canónica de columnas cuyos tipos/longitudes se actualizan automáticamente.
/// No incluye columnas con FK (articulos.cod / lotes.ean), nticket serie B ni arqueos.hora.
const QVector<ReglaColumnaEsquema> &reglasColumnasEsquema() {
  static const QVector<ReglaColumnaEsquema> kReglas = {
      // Descripciones de artículos y líneas (evitar truncado con articulos.descripcion VARCHAR(255))
      {"articulos", "descripcion", "varchar", 255, 0, 0, nullptr,
       "ALTER TABLE `articulos` MODIFY COLUMN `descripcion` VARCHAR(255) DEFAULT NULL"},
      {"lineasticket", "descripcion", "varchar", 255, 0, 0, nullptr,
       "ALTER TABLE `lineasticket` MODIFY COLUMN `descripcion` VARCHAR(255) NOT NULL"},
      {"lineasticket_tmp", "descripcion", "varchar", 255, 0, 0, nullptr,
       "ALTER TABLE `lineasticket_tmp` MODIFY COLUMN `descripcion` VARCHAR(255) NOT NULL"},
      {"lineaspedido", "descripcion", "varchar", 255, 0, 0, nullptr,
       "ALTER TABLE `lineaspedido` MODIFY COLUMN `descripcion` VARCHAR(255) NOT NULL"},
      {"lineaspedido_tmp", "descripcion", "varchar", 255, 0, 0, nullptr,
       "ALTER TABLE `lineaspedido_tmp` MODIFY COLUMN `descripcion` VARCHAR(255) NOT NULL"},
      {"entradaGenero", "descripcion", "varchar", 255, 0, 0, nullptr,
       "ALTER TABLE `entradaGenero` MODIFY COLUMN `descripcion` VARCHAR(255) NOT NULL"},
      {"entradaGenero_tmp", "descripcion", "varchar", 255, 0, 0, nullptr,
       "ALTER TABLE `entradaGenero_tmp` MODIFY COLUMN `descripcion` VARCHAR(255) NOT NULL"},
      {"salidaGenero", "descripcion", "varchar", 255, 0, 0, nullptr,
       "ALTER TABLE `salidaGenero` MODIFY COLUMN `descripcion` VARCHAR(255) NOT NULL"},
      {"salidaGenero_tmp", "descripcion", "varchar", 255, 0, 0, nullptr,
       "ALTER TABLE `salidaGenero_tmp` MODIFY COLUMN `descripcion` VARCHAR(255) NOT NULL"},
      {"prestamos", "producto", "varchar", 255, 0, 0, nullptr,
       "ALTER TABLE `prestamos` MODIFY COLUMN `producto` VARCHAR(255) DEFAULT NULL"},

      // Identificadores textuales unificados (nticket conserva texto para Serie B 'B' + num)
      {"lineasticket", "nticket", "varchar", 32, 0, 0, nullptr,
       "ALTER TABLE `lineasticket` MODIFY COLUMN `nticket` VARCHAR(32) NOT NULL"},
      {"facturas", "nFactura", "varchar", 50, 0, 0, nullptr,
       "ALTER TABLE `facturas` MODIFY COLUMN `nFactura` VARCHAR(50) NOT NULL"},

      // Corrección del default literal '""' en arqueos.usuario
      {"arqueos", "usuario", "varchar", 50, 0, 0, "\"\"",
       "ALTER TABLE `arqueos` MODIFY COLUMN `usuario` VARCHAR(50) DEFAULT ''"},

      // Alineación de usuarios.clave (hash SHA-256) y tiendas.usuario entre nube y local
      {"usuarios", "clave", "varchar", 64, 0, 0, nullptr,
       "ALTER TABLE `usuarios` MODIFY COLUMN `clave` VARCHAR(64) NOT NULL"},
      {"tiendas", "usuario", "varchar", 100, 0, 0, nullptr,
       "ALTER TABLE `tiendas` MODIFY COLUMN `usuario` VARCHAR(100) DEFAULT NULL"},

      // Importes, costes y porcentajes: FLOAT/DOUBLE -> DECIMAL exacto
      {"articulos", "pvp", "decimal", 0, 10, 2, nullptr,
       "ALTER TABLE `articulos` MODIFY COLUMN `pvp` DECIMAL(10,2) NOT NULL"},

      {"pedidos", "descuento", "decimal", 0, 5, 2, nullptr,
       "ALTER TABLE `pedidos` MODIFY COLUMN `descuento` DECIMAL(5,2) NOT NULL DEFAULT 0.00"},
      {"pedidos", "totalbase", "decimal", 0, 12, 2, nullptr,
       "ALTER TABLE `pedidos` MODIFY COLUMN `totalbase` DECIMAL(12,2) NOT NULL DEFAULT 0.00"},
      {"pedidos", "totaliva", "decimal", 0, 12, 2, nullptr,
       "ALTER TABLE `pedidos` MODIFY COLUMN `totaliva` DECIMAL(12,2) NOT NULL DEFAULT 0.00"},
      {"pedidos", "totalre", "decimal", 0, 12, 2, nullptr,
       "ALTER TABLE `pedidos` MODIFY COLUMN `totalre` DECIMAL(12,2) NOT NULL DEFAULT 0.00"},
      {"pedidos", "total", "decimal", 0, 12, 2, nullptr,
       "ALTER TABLE `pedidos` MODIFY COLUMN `total` DECIMAL(12,2) NOT NULL DEFAULT 0.00"},

      {"albaranes", "totalBase", "decimal", 0, 12, 2, nullptr,
       "ALTER TABLE `albaranes` MODIFY COLUMN `totalBase` DECIMAL(12,2) NOT NULL"},
      {"albaranes", "totalIva", "decimal", 0, 12, 2, nullptr,
       "ALTER TABLE `albaranes` MODIFY COLUMN `totalIva` DECIMAL(12,2) NOT NULL"},
      {"albaranes", "totalRe", "decimal", 0, 12, 2, nullptr,
       "ALTER TABLE `albaranes` MODIFY COLUMN `totalRe` DECIMAL(12,2) NOT NULL"},
      {"albaranes", "total", "decimal", 0, 12, 2, nullptr,
       "ALTER TABLE `albaranes` MODIFY COLUMN `total` DECIMAL(12,2) NOT NULL"},

      {"facturas", "totalBase", "decimal", 0, 12, 2, nullptr,
       "ALTER TABLE `facturas` MODIFY COLUMN `totalBase` DECIMAL(12,2) NOT NULL"},
      {"facturas", "totalIva", "decimal", 0, 12, 2, nullptr,
       "ALTER TABLE `facturas` MODIFY COLUMN `totalIva` DECIMAL(12,2) NOT NULL"},
      {"facturas", "totalRe", "decimal", 0, 12, 2, nullptr,
       "ALTER TABLE `facturas` MODIFY COLUMN `totalRe` DECIMAL(12,2) NOT NULL"},
      {"facturas", "total", "decimal", 0, 12, 2, nullptr,
       "ALTER TABLE `facturas` MODIFY COLUMN `total` DECIMAL(12,2) NOT NULL"},

      {"arqueos", "ventasEfectivo", "decimal", 0, 12, 2, nullptr,
       "ALTER TABLE `arqueos` MODIFY COLUMN `ventasEfectivo` DECIMAL(12,2) DEFAULT NULL"},
      {"arqueos", "ventasTarjeta", "decimal", 0, 12, 2, nullptr,
       "ALTER TABLE `arqueos` MODIFY COLUMN `ventasTarjeta` DECIMAL(12,2) DEFAULT NULL"},
      {"arqueos", "entradas", "decimal", 0, 12, 2, nullptr,
       "ALTER TABLE `arqueos` MODIFY COLUMN `entradas` DECIMAL(12,2) DEFAULT NULL"},
      {"arqueos", "efectivoReal", "decimal", 0, 12, 2, nullptr,
       "ALTER TABLE `arqueos` MODIFY COLUMN `efectivoReal` DECIMAL(12,2) DEFAULT NULL"},
      {"arqueos", "descuadre", "decimal", 0, 12, 2, nullptr,
       "ALTER TABLE `arqueos` MODIFY COLUMN `descuadre` DECIMAL(12,2) DEFAULT NULL"},
      {"arqueos", "efectivoContado", "decimal", 0, 12, 2, nullptr,
       "ALTER TABLE `arqueos` MODIFY COLUMN `efectivoContado` DECIMAL(12,2) DEFAULT 0.00"},

      {"lineaspedido", "costo", "decimal", 0, 10, 3, nullptr,
       "ALTER TABLE `lineaspedido` MODIFY COLUMN `costo` DECIMAL(10,3) NOT NULL"},
      {"lineaspedido", "descuento1", "decimal", 0, 5, 2, nullptr,
       "ALTER TABLE `lineaspedido` MODIFY COLUMN `descuento1` DECIMAL(5,2) NOT NULL"},
      {"lineaspedido", "base", "decimal", 0, 10, 3, nullptr,
       "ALTER TABLE `lineaspedido` MODIFY COLUMN `base` DECIMAL(10,3) NOT NULL"},
      {"lineaspedido", "tipoIva", "decimal", 0, 5, 2, nullptr,
       "ALTER TABLE `lineaspedido` MODIFY COLUMN `tipoIva` DECIMAL(5,2) NOT NULL DEFAULT 0.00"},
      {"lineaspedido", "totalbase", "decimal", 0, 10, 2, nullptr,
       "ALTER TABLE `lineaspedido` MODIFY COLUMN `totalbase` DECIMAL(10,2) NOT NULL"},
      {"lineaspedido", "iva", "decimal", 0, 10, 2, nullptr,
       "ALTER TABLE `lineaspedido` MODIFY COLUMN `iva` DECIMAL(10,2) NOT NULL"},
      {"lineaspedido", "re", "decimal", 0, 10, 2, nullptr,
       "ALTER TABLE `lineaspedido` MODIFY COLUMN `re` DECIMAL(10,2) NOT NULL"},
      {"lineaspedido", "pvp", "decimal", 0, 10, 2, nullptr,
       "ALTER TABLE `lineaspedido` MODIFY COLUMN `pvp` DECIMAL(10,2) NOT NULL"},

      {"lineaspedido_tmp", "costo", "decimal", 0, 10, 3, nullptr,
       "ALTER TABLE `lineaspedido_tmp` MODIFY COLUMN `costo` DECIMAL(10,3) NOT NULL"},
      {"lineaspedido_tmp", "descuento1", "decimal", 0, 5, 2, nullptr,
       "ALTER TABLE `lineaspedido_tmp` MODIFY COLUMN `descuento1` DECIMAL(5,2) NOT NULL"},
      {"lineaspedido_tmp", "base", "decimal", 0, 10, 3, nullptr,
       "ALTER TABLE `lineaspedido_tmp` MODIFY COLUMN `base` DECIMAL(10,3) NOT NULL"},
      {"lineaspedido_tmp", "tipoIva", "decimal", 0, 5, 2, nullptr,
       "ALTER TABLE `lineaspedido_tmp` MODIFY COLUMN `tipoIva` DECIMAL(5,2) NOT NULL DEFAULT 0.00"},
      {"lineaspedido_tmp", "totalbase", "decimal", 0, 10, 2, nullptr,
       "ALTER TABLE `lineaspedido_tmp` MODIFY COLUMN `totalbase` DECIMAL(10,2) NOT NULL"},
      {"lineaspedido_tmp", "iva", "decimal", 0, 10, 2, nullptr,
       "ALTER TABLE `lineaspedido_tmp` MODIFY COLUMN `iva` DECIMAL(10,2) NOT NULL"},
      {"lineaspedido_tmp", "re", "decimal", 0, 10, 2, nullptr,
       "ALTER TABLE `lineaspedido_tmp` MODIFY COLUMN `re` DECIMAL(10,2) NOT NULL"},
      {"lineaspedido_tmp", "pvp", "decimal", 0, 10, 2, nullptr,
       "ALTER TABLE `lineaspedido_tmp` MODIFY COLUMN `pvp` DECIMAL(10,2) NOT NULL"},

      {"lineasticket_tmp", "iva", "decimal", 0, 10, 2, nullptr,
       "ALTER TABLE `lineasticket_tmp` MODIFY COLUMN `iva` DECIMAL(10,2) NOT NULL DEFAULT 0.00"},
      {"lineasticket_tmp", "precio", "decimal", 0, 10, 2, nullptr,
       "ALTER TABLE `lineasticket_tmp` MODIFY COLUMN `precio` DECIMAL(10,2) NOT NULL DEFAULT 0.00"},
      {"lineasticket_tmp", "descuento", "decimal", 0, 10, 2, nullptr,
       "ALTER TABLE `lineasticket_tmp` MODIFY COLUMN `descuento` DECIMAL(10,2) NOT NULL DEFAULT 0.00"},
      {"lineasticket_tmp", "totallinea", "decimal", 0, 10, 2, nullptr,
       "ALTER TABLE `lineasticket_tmp` MODIFY COLUMN `totallinea` DECIMAL(10,2) NOT NULL DEFAULT 0.00"},

      {"entradasSalidas", "cantidad", "decimal", 0, 10, 2, nullptr,
       "ALTER TABLE `entradasSalidas` MODIFY COLUMN `cantidad` DECIMAL(10,2) DEFAULT NULL"},
      {"entradaGenero", "pvp", "decimal", 0, 10, 2, nullptr,
       "ALTER TABLE `entradaGenero` MODIFY COLUMN `pvp` DECIMAL(10,2) NOT NULL"},
      {"entradaGenero_tmp", "pvp", "decimal", 0, 10, 2, nullptr,
       "ALTER TABLE `entradaGenero_tmp` MODIFY COLUMN `pvp` DECIMAL(10,2) NOT NULL"},
      {"salidaGenero", "pvp", "decimal", 0, 10, 2, nullptr,
       "ALTER TABLE `salidaGenero` MODIFY COLUMN `pvp` DECIMAL(10,2) NOT NULL"},
      {"salidaGenero_tmp", "pvp", "decimal", 0, 10, 2, nullptr,
       "ALTER TABLE `salidaGenero_tmp` MODIFY COLUMN `pvp` DECIMAL(10,2) NOT NULL"},
      {"vales", "cantidad", "decimal", 0, 10, 2, nullptr,
       "ALTER TABLE `vales` MODIFY COLUMN `cantidad` DECIMAL(10,2) DEFAULT NULL"},
      {"encargos", "anticipo", "decimal", 0, 10, 2, nullptr,
       "ALTER TABLE `encargos` MODIFY COLUMN `anticipo` DECIMAL(10,2) DEFAULT 0.00"},
      {"comprasClienteTMP", "cantidad", "decimal", 0, 10, 2, nullptr,
       "ALTER TABLE `comprasClienteTMP` MODIFY COLUMN `cantidad` DECIMAL(10,2) DEFAULT NULL"},
      {"ventasClienteTMP", "cantidad", "decimal", 0, 12, 2, nullptr,
       "ALTER TABLE `ventasClienteTMP` MODIFY COLUMN `cantidad` DECIMAL(12,2) DEFAULT NULL"},
      {"impuestos", "porcentaje", "decimal", 0, 5, 2, nullptr,
       "ALTER TABLE `impuestos` MODIFY COLUMN `porcentaje` DECIMAL(5,2) DEFAULT NULL"},
      {"impuestos", "recargo", "decimal", 0, 5, 2, nullptr,
       "ALTER TABLE `impuestos` MODIFY COLUMN `recargo` DECIMAL(5,2) DEFAULT NULL"},
      {"historico_precios", "precio_viejo", "decimal", 0, 10, 3, nullptr,
       "ALTER TABLE `historico_precios` MODIFY COLUMN `precio_viejo` DECIMAL(10,3) DEFAULT NULL"},
      {"historico_precios", "precio_nuevo", "decimal", 0, 10, 3, nullptr,
       "ALTER TABLE `historico_precios` MODIFY COLUMN `precio_nuevo` DECIMAL(10,3) DEFAULT NULL"},
      {"precios_tienda", "pvp", "decimal", 0, 10, 3, nullptr,
       "ALTER TABLE `precios_tienda` MODIFY COLUMN `pvp` DECIMAL(10,3) DEFAULT 0.000"},
      {"precios_tienda", "precio_venta", "decimal", 0, 10, 3, nullptr,
       "ALTER TABLE `precios_tienda` MODIFY COLUMN `precio_venta` DECIMAL(10,3) DEFAULT 0.000"},
  };
  return kReglas;
}

bool cumpleReglaColumna(const InfoColumnaEsquema &info,
                        const ReglaColumnaEsquema &regla) {
  const QString tipoEsp = QString::fromLatin1(regla.tipoEsperado);
  if (info.tipo != tipoEsp)
    return false;
  if (tipoEsp == QLatin1String("varchar")) {
    if (info.maxLen < regla.longitudMin)
      return false;
  } else if (tipoEsp == QLatin1String("decimal")) {
    if (info.precision < regla.precisionEsp || info.escala != regla.escalaEsp)
      return false;
  }
  if (regla.defaultProhibido != nullptr && info.tieneDefault) {
    // En MariaDB column_default puede venir con o sin comillas simples alrededor
    QString defLimpio = info.colDefault.trimmed();
    if (defLimpio.startsWith(QLatin1Char('\'')) &&
        defLimpio.endsWith(QLatin1Char('\'')) && defLimpio.size() >= 2) {
      defLimpio = defLimpio.mid(1, defLimpio.size() - 2);
    }
    if (defLimpio == QString::fromLatin1(regla.defaultProhibido))
      return false;
  }
  return true;
}

/// @brief Índices estrictamente duplicados que se pueden eliminar si existe el índice equivalente.
struct ReglaIndiceDuplicado {
  const char *tabla;
  const char *indiceSobrar;
  const char *indiceRequerido; // Debe existir en la tabla para poder borrar el duplicado
};

const QVector<ReglaIndiceDuplicado> &reglasIndicesDuplicados() {
  static const QVector<ReglaIndiceDuplicado> kIndices = {
      {"articulos", "ka", "PRIMARY"},
      {"articulos", "idx_ean", "PRIMARY"},
      {"articulos", "idx_articulos_updated", "updated_at"},
      {"articulos", "updated_at_2", "updated_at"},
      {"clientes", "idCliente", "PRIMARY"},
      {"clientes", "idx_clientes_updated", "updated_at"},
      {"clientes", "updated_at_2", "updated_at"},
      {"lineasticket", "id", "PRIMARY"},
      {"lineasticket_tmp", "id", "PRIMARY"},
      {"codaux", "idx_codaux_updated", "updated_at"},
      {"codaux", "updated_at_2", "updated_at"},
      {"fabricantes", "idx_fabricantes_updated", "updated_at"},
      {"fabricantes", "updated_at_2", "updated_at"},
      {"familias", "idx_familias_updated", "updated_at"},
      {"familias", "updated_at_2", "updated_at"},
      {"formatos", "idx_formatos_updated", "updated_at"},
      {"formatos", "updated_at_2", "updated_at"},
      {"fpago", "idx_fpago_updated", "updated_at"},
      {"fpago", "updated_at_2", "updated_at"},
      {"impuestos", "idx_impuestos_updated", "updated_at"},
      {"impuestos", "updated_at_2", "updated_at"},
      {"motivosEntrada", "idx_motivosEntrada_updated", "updated_at"},
      {"motivosEntrada", "updated_at_2", "updated_at"},
      {"permisos", "idx_permisos_updated", "updated_at"},
      {"permisos", "updated_at_2", "updated_at"},
      {"proveedores", "idx_proveedores_updated", "updated_at"},
      {"proveedores", "updated_at_2", "updated_at"},
      {"usuarios", "idx_usuarios_updated", "updated_at"},
      {"usuarios", "updated_at_2", "updated_at"},
      {"vales", "idx_vales_updated", "updated_at"},
      {"vales", "updated_at_2", "updated_at"},
  };
  return kIndices;
}

QHash<QString, InfoColumnaEsquema> cargarMetadatosColumnas(QSqlDatabase db) {
  QHash<QString, InfoColumnaEsquema> mapa;
  QSqlQuery q(db);
  if (!q.exec("SELECT TABLE_NAME, COLUMN_NAME, LOWER(DATA_TYPE), "
              "COALESCE(CHARACTER_MAXIMUM_LENGTH, 0), "
              "COALESCE(NUMERIC_PRECISION, 0), COALESCE(NUMERIC_SCALE, 0), "
              "COLUMN_DEFAULT "
              "FROM information_schema.columns "
              "WHERE table_schema = DATABASE()")) {
    return mapa;
  }
  while (q.next()) {
    const QString clave = q.value(0).toString().toLower() + QLatin1Char('.') +
                          q.value(1).toString().toLower();
    InfoColumnaEsquema info;
    info.tipo = q.value(2).toString();
    info.maxLen = q.value(3).toLongLong();
    info.precision = q.value(4).toInt();
    info.escala = q.value(5).toInt();
    info.tieneDefault = !q.value(6).isNull();
    info.colDefault = info.tieneDefault ? q.value(6).toString() : QString();
    mapa.insert(clave, info);
  }
  return mapa;
}

QHash<QString, QSet<QString>> cargarIndicesPorTabla(QSqlDatabase db) {
  QHash<QString, QSet<QString>> mapa;
  QSqlQuery q(db);
  if (!q.exec("SELECT DISTINCT TABLE_NAME, INDEX_NAME "
              "FROM information_schema.statistics "
              "WHERE table_schema = DATABASE()")) {
    return mapa;
  }
  while (q.next()) {
    mapa[q.value(0).toString().toLower()].insert(q.value(1).toString());
  }
  return mapa;
}

} // namespace

void baseDatos::asegurarTiposDatosYLongitudes(QSqlDatabase db, bool forzar) {
  if (!db.isValid() || !db.isOpen())
    return;

  // Evitar repetir la comprobación en el mismo arranque/sesión (p. ej. conectar() + SyncManager)
  static QMutex s_mutexBds;
  static QSet<QString> s_bdsComprobadas;
  const QString claveBd = QStringLiteral("%1:%2/%3")
                              .arg(db.hostName().trimmed().toLower())
                              .arg(db.port())
                              .arg(db.databaseName().trimmed().toLower());
  {
    QMutexLocker locker(&s_mutexBds);
    if (!forzar && s_bdsComprobadas.contains(claveBd))
      return;
  }

  // 1. Cargar metadatos actuales de columnas e índices en dos consultas únicas
  const QHash<QString, InfoColumnaEsquema> columnas = cargarMetadatosColumnas(db);
  if (columnas.isEmpty())
    return;
  QHash<QString, QSet<QString>> indices = cargarIndicesPorTabla(db);

  // Acumular cláusulas ALTER por tabla para ejecutar UNA sola reconstrucción por tabla
  struct PlanTabla {
    QString nombreReal;
    QStringList clausulas;
  };
  QHash<QString, PlanTabla> planes;
  QStringList ordenTablas;
  auto agregarClausula = [&planes, &ordenTablas](const QString &tabla,
                                                 const QString &clausula) {
    const QString tLow = tabla.toLower();
    if (!planes.contains(tLow)) {
      planes.insert(tLow, PlanTabla{tabla, {}});
      ordenTablas.append(tLow);
    }
    planes[tLow].clausulas.append(clausula);
  };

  for (const auto &regla : reglasColumnasEsquema()) {
    const QString tabla = QString::fromLatin1(regla.tabla);
    const QString clave =
        tabla.toLower() + QLatin1Char('.') +
        QString::fromLatin1(regla.columna).toLower();
    auto it = columnas.constFind(clave);
    if (it == columnas.constEnd())
      continue; // La tabla/columna no existe en esta BD (p. ej. nube sin facturas)
    if (cumpleReglaColumna(it.value(), regla))
      continue;

    // Extraer la cláusula "MODIFY COLUMN ..." de alterSql para agruparla con el resto de la tabla
    const QString sqlCompleto = QString::fromLatin1(regla.alterSql);
    const int posModify =
        sqlCompleto.indexOf(QStringLiteral("MODIFY COLUMN"), 0, Qt::CaseInsensitive);
    if (posModify >= 0) {
      agregarClausula(tabla, sqlCompleto.mid(posModify).trimmed());
    }
  }

  // 2. Añadir PRIMARY KEY (id) en albaranes y facturas si aún no la tienen,
  //    y eliminar sus índices id_2 / id redundantes en el mismo ALTER TABLE
  for (const QString &tabla : {QStringLiteral("albaranes"), QStringLiteral("facturas")}) {
    const QString tLow = tabla.toLower();
    if (!indices.contains(tLow))
      continue;
    QSet<QString> &idxSet = indices[tLow];
    const bool tienePk = idxSet.contains(QStringLiteral("PRIMARY"));
    bool tendraPk = tienePk;
    if (!tienePk && columnas.contains(tLow + QStringLiteral(".id"))) {
      agregarClausula(tabla, QStringLiteral("ADD PRIMARY KEY (`id`)"));
      tendraPk = true;
    }
    if (tendraPk) {
      for (const QString &idxRed : {QStringLiteral("id_2"), QStringLiteral("id")}) {
        if (idxSet.contains(idxRed)) {
          agregarClausula(tabla, QStringLiteral("DROP INDEX `%1`").arg(idxRed));
          idxSet.remove(idxRed);
        }
      }
    }
  }

  // 3. Eliminar índices estrictamente duplicados cuando ya existe el equivalente
  for (const auto &reglaIdx : reglasIndicesDuplicados()) {
    const QString tabla = QString::fromLatin1(reglaIdx.tabla);
    const QString tLow = tabla.toLower();
    auto it = indices.find(tLow);
    if (it == indices.end())
      continue;
    const QString idxSobrar = QString::fromLatin1(reglaIdx.indiceSobrar);
    const QString idxReq = QString::fromLatin1(reglaIdx.indiceRequerido);
    if (it->contains(idxSobrar) && it->contains(idxReq)) {
      agregarClausula(tabla, QStringLiteral("DROP INDEX `%1`").arg(idxSobrar));
      it->remove(idxSobrar);
    }
  }

  // 4. Ejecutar un único ALTER TABLE por cada tabla que necesite cambios
  for (const QString &tLow : ordenTablas) {
    const PlanTabla &plan = planes.value(tLow);
    if (plan.clausulas.isEmpty())
      continue;

    const QString sqlAgrupado =
        QStringLiteral("ALTER TABLE `%1` %2")
            .arg(plan.nombreReal, plan.clausulas.join(QStringLiteral(", ")));
    QSqlQuery qAlter(db);
    if (qAlter.exec(sqlAgrupado)) {
      qInfo() << "Migración agrupada aplicada en" << plan.nombreReal << "("
              << plan.clausulas.size() << "cambios)";
    } else {
      qWarning() << "ALTER agrupado falló en" << plan.nombreReal
                 << ", reintentando cláusula a cláusula:"
                 << qAlter.lastError().text();
      // Fallback individual para que un único fallo aislado no bloquee el resto
      for (const QString &clausula : plan.clausulas) {
        QSqlQuery qInd(db);
        const QString sqlInd =
            QStringLiteral("ALTER TABLE `%1` %2").arg(plan.nombreReal, clausula);
        if (!qInd.exec(sqlInd)) {
          qWarning() << "Error migrando" << plan.nombreReal << clausula << ":"
                     << qInd.lastError().text();
        }
      }
    }
  }

  // Marcar esta BD como comprobada en la sesión actual
  {
    QMutexLocker locker(&s_mutexBds);
    s_bdsComprobadas.insert(claveBd);
  }
}

QStringList baseDatos::verificarTiposDatosYLongitudes(QSqlDatabase db) {
  QStringList discrepancias;
  if (!db.isValid() || !db.isOpen()) {
    discrepancias << QStringLiteral("Conexión de base de datos no disponible.");
    return discrepancias;
  }

  const QHash<QString, InfoColumnaEsquema> columnas = cargarMetadatosColumnas(db);
  for (const auto &regla : reglasColumnasEsquema()) {
    const QString clave = QString::fromLatin1(regla.tabla).toLower() +
                          QLatin1Char('.') +
                          QString::fromLatin1(regla.columna).toLower();
    auto it = columnas.constFind(clave);
    if (it == columnas.constEnd())
      continue;
    if (!cumpleReglaColumna(it.value(), regla)) {
      discrepancias << QStringLiteral("%1.%2 tiene tipo %3 (se actualizará automáticamente)")
                           .arg(QString::fromLatin1(regla.tabla),
                                QString::fromLatin1(regla.columna),
                                it.value().tipo.toUpper());
    }
  }

  const QHash<QString, QSet<QString>> indices = cargarIndicesPorTabla(db);
  for (const QString &tabla : {QStringLiteral("albaranes"), QStringLiteral("facturas")}) {
    const QString tLow = tabla.toLower();
    if (indices.contains(tLow) && !indices[tLow].contains(QStringLiteral("PRIMARY"))) {
      discrepancias << QStringLiteral("%1 sin PRIMARY KEY (id)").arg(tabla);
    }
  }
  for (const auto &reglaIdx : reglasIndicesDuplicados()) {
    const QString tLow = QString::fromLatin1(reglaIdx.tabla).toLower();
    if (indices.contains(tLow) &&
        indices[tLow].contains(QString::fromLatin1(reglaIdx.indiceSobrar)) &&
        indices[tLow].contains(QString::fromLatin1(reglaIdx.indiceRequerido))) {
      discrepancias << QStringLiteral("Índice duplicado %1.%2")
                           .arg(QString::fromLatin1(reglaIdx.tabla),
                                QString::fromLatin1(reglaIdx.indiceSobrar));
    }
  }

  return discrepancias;
}

DatosOnlineArticulo baseDatos::extraerDatosOnline(const QSqlRecord &rec) {
  DatosOnlineArticulo d;
  if (rec.isEmpty())
    return d;

  auto leerBool = [&rec](const char *col) -> bool {
    int idx = rec.indexOf(col);
    return (idx >= 0 && !rec.value(idx).isNull()) ? rec.value(idx).toInt() != 0 : false;
  };
  auto leerFecha = [&rec](const char *col) -> QString {
    int idx = rec.indexOf(col);
    if (idx < 0 || rec.value(idx).isNull())
      return QString();
    QDate fecha = rec.value(idx).toDate();
    if (fecha.isValid())
      return fecha.toString("yyyy-MM-dd");
    // Fallback por si el driver devolvió cadena directamente
    QDate desdeTexto = QDate::fromString(rec.value(idx).toString().left(10), "yyyy-MM-dd");
    return desdeTexto.isValid() ? desdeTexto.toString("yyyy-MM-dd") : QString();
  };

  d.disponibleOnline = leerBool("disponible_online");
  if (rec.indexOf("descuento_online") >= 0)
    d.descuentoOnline = rec.value("descuento_online").toDouble();
  if (rec.indexOf("precio_online") >= 0 && !rec.value("precio_online").isNull())
    d.precioOnline = rec.value("precio_online").toDouble();
  if (rec.indexOf("nombre_online") >= 0 && !rec.value("nombre_online").isNull())
    d.nombreOnline = rec.value("nombre_online").toString();
  if (rec.indexOf("descripcion_online") >= 0 && !rec.value("descripcion_online").isNull())
    d.descripcionOnline = rec.value("descripcion_online").toString();
  if (rec.indexOf("peso_gramos") >= 0)
    d.pesoGramos = rec.value("peso_gramos").toInt();
  if (rec.indexOf("stock_minimo_online") >= 0)
    d.stockMinimoOnline = rec.value("stock_minimo_online").toInt();
  d.fechaInicioOferta = leerFecha("fecha_inicio_oferta");
  d.fechaFinOferta = leerFecha("fecha_fin_oferta");
  d.destacadoOnline = leerBool("destacado_online");
  d.soloRecogidaTienda = leerBool("solo_recogida_tienda");
  d.envioFrio = leerBool("envio_frio");
  d.permitirSinStock = leerBool("permitir_sin_stock");
  if (rec.indexOf("wc_product_id") >= 0 && !rec.value("wc_product_id").isNull()) {
    const int val = rec.value("wc_product_id").toInt();
    d.wcProductId = val > 0 ? val : 0;
  }
  if (rec.indexOf("wc_media_id") >= 0 && !rec.value("wc_media_id").isNull()) {
    const int val = rec.value("wc_media_id").toInt();
    d.wcMediaId = val > 0 ? val : 0;
  }
  if (rec.indexOf("wc_media_hash") >= 0 && !rec.value("wc_media_hash").isNull()) {
    d.wcMediaHash = rec.value("wc_media_hash").toString().trimmed();
  }

  return d;
}

/**
 * @brief Calcula la huella SHA-256 en hexadecimal (64 caracteres) del contenido de un archivo.
 *        Permite detectar cambios reales de imagen aunque conserve el mismo nombre (<cod>.jpg).
 */
QString baseDatos::calcularSha256Archivo(const QString &rutaArchivo) {
  if (rutaArchivo.trimmed().isEmpty())
    return QString();
  QFile f(rutaArchivo);
  if (!f.exists() || !f.open(QIODevice::ReadOnly))
    return QString();
  QCryptographicHash hash(QCryptographicHash::Sha256);
  if (!hash.addData(&f))
    return QString();
  return QString::fromLatin1(hash.result().toHex());
}

/**
 * @brief Actualiza en la tabla `articulos` el enlace WooCommerce y, si procede,
 *        el identificador de medio WordPress (`wc_media_id`) y su huella (`wc_media_hash`).
 */
bool baseDatos::actualizarEstadoMediaWoo(QSqlDatabase db, const QString &cod,
                                         int wcProductId, bool actualizarMedia,
                                         int wcMediaId,
                                         const QString &wcMediaHash) {
  const QString codLimpio = cod.trimmed();
  if (!db.isValid() || !db.isOpen() || codLimpio.isEmpty())
    return false;

  QStringList asignaciones;
  QVariantList valores;
  if (wcProductId > 0) {
    asignaciones << QStringLiteral("wc_product_id = ?");
    valores << wcProductId;
  }
  if (actualizarMedia) {
    asignaciones << QStringLiteral("wc_media_id = ?");
    valores << ((wcMediaId > 0) ? QVariant(wcMediaId) : QVariant());
    asignaciones << QStringLiteral("wc_media_hash = ?");
    const QString h = wcMediaHash.trimmed();
    valores << (h.isEmpty() ? QVariant() : QVariant(h));
  }
  if (asignaciones.isEmpty())
    return true;

  QSqlQuery q(db);
  q.prepare(QStringLiteral("UPDATE articulos SET %1 WHERE cod = ?")
                .arg(asignaciones.join(QStringLiteral(", "))));
  for (const QVariant &v : valores) {
    q.addBindValue(v);
  }
  q.addBindValue(codLimpio);
  if (!q.exec()) {
    qWarning() << "Error actualizando estado WooCommerce/media en articulos para"
               << codLimpio << ":" << q.lastError().text();
    return false;
  }
  return true;
}

/**
 * @brief Crea de forma idempotente la tabla `wc_pedidos_importados` (anti-duplicados y datos para factura web).
 */
void baseDatos::asegurarTablaPedidosWoo(QSqlDatabase db) {
  if (!db.isValid() || !db.isOpen())
    return;
  QSqlQuery q(db);
  const QString sql = QStringLiteral(
      "CREATE TABLE IF NOT EXISTS `wc_pedidos_importados` ("
      "  `wc_order_id` INT(11) NOT NULL,"
      "  `wc_order_number` VARCHAR(32) NOT NULL DEFAULT '',"
      "  `nticket` VARCHAR(32) NOT NULL DEFAULT '',"
      "  `id_tienda` INT(11) NOT NULL DEFAULT 1,"
      "  `id_cliente` INT(11) NOT NULL DEFAULT 1,"
      "  `fecha_pedido` DATE DEFAULT NULL,"
      "  `total_web` DECIMAL(10,2) NOT NULL DEFAULT 0.00,"
      "  `metodo_pago_web` VARCHAR(100) DEFAULT NULL,"
      "  `envio_texto` TEXT DEFAULT NULL,"
      "  `estado_wc_final` VARCHAR(32) DEFAULT 'completed',"
      "  `fecha_importacion` DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP,"
      "  PRIMARY KEY (`wc_order_id`),"
      "  INDEX `idx_wc_pedidos_nticket` (`nticket`)"
      ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4");
  if (!q.exec(sql)) {
    qWarning() << "Error creando tabla wc_pedidos_importados:"
               << q.lastError().text();
  }
}

/**
 * @brief Registra un pedido WooCommerce como importado/facturado en local y, si está disponible, en la nube.
 */
bool baseDatos::registrarPedidoWebImportado(QSqlDatabase dbLocal,
                                            const DatosPedidoWebTicket &info) {
  if (!dbLocal.isValid() || !dbLocal.isOpen() || info.wcOrderId <= 0)
    return false;

  asegurarTablaPedidosWoo(dbLocal);
  const int idTienda = conf ? conf->getIdTienda() : 1;

  auto insertarEn = [&info, idTienda](QSqlDatabase db) -> bool {
    QSqlQuery q(db);
    q.prepare(
        "INSERT INTO wc_pedidos_importados "
        "(wc_order_id, wc_order_number, nticket, id_tienda, id_cliente, "
        "fecha_pedido, total_web, metodo_pago_web, envio_texto, estado_wc_final) "
        "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
        "ON DUPLICATE KEY UPDATE "
        "nticket = VALUES(nticket), "
        "id_cliente = VALUES(id_cliente), "
        "total_web = VALUES(total_web), "
        "metodo_pago_web = VALUES(metodo_pago_web), "
        "envio_texto = VALUES(envio_texto), "
        "estado_wc_final = VALUES(estado_wc_final)");
    q.addBindValue(info.wcOrderId);
    q.addBindValue(info.wcOrderNumber.trimmed());
    q.addBindValue(info.nticket.trimmed());
    q.addBindValue(idTienda);
    q.addBindValue(qMax(1, info.idCliente));
    const QString fPed = info.fechaPedido.trimmed();
    q.addBindValue(fPed.isEmpty() ? QVariant() : QVariant(fPed));
    q.addBindValue(info.totalWeb);
    q.addBindValue(info.metodoPagoWeb.trimmed().left(100));
    q.addBindValue(info.envioTexto.trimmed());
    q.addBindValue(info.estadoWcFinal.trimmed().isEmpty()
                       ? QStringLiteral("completed")
                       : info.estadoWcFinal.trimmed().left(32));
    if (!q.exec()) {
      qWarning() << "Error registrando pedido web importado #" << info.wcOrderId
                 << ":" << q.lastError().text();
      return false;
    }
    return true;
  };

  const bool okLocal = insertarEn(dbLocal);

  if (QSqlDatabase::contains(SyncManager::CONEXION_NUBE)) {
    QSqlDatabase dbNube = QSqlDatabase::database(SyncManager::CONEXION_NUBE);
    if (dbNube.isValid() && dbNube.isOpen()) {
      asegurarTablaPedidosWoo(dbNube);
      insertarEn(dbNube);
    }
  }
  return okLocal;
}

/**
 * @brief Comprueba en local (y como respaldo en nube) si un pedido WooCommerce ya fue importado.
 */
bool baseDatos::pedidoWebYaImportado(QSqlDatabase dbLocal, int wcOrderId,
                                     QString *nTicketOut) {
  if (wcOrderId <= 0)
    return false;

  auto buscarEn = [wcOrderId, nTicketOut](QSqlDatabase db) -> bool {
    if (!db.isValid() || !db.isOpen())
      return false;
    QSqlQuery q(db);
    q.prepare("SELECT nticket FROM wc_pedidos_importados WHERE wc_order_id = ? LIMIT 1");
    q.addBindValue(wcOrderId);
    if (q.exec() && q.next()) {
      if (nTicketOut)
        *nTicketOut = q.value(0).toString().trimmed();
      return true;
    }
    return false;
  };

  if (buscarEn(dbLocal))
    return true;

  if (QSqlDatabase::contains(SyncManager::CONEXION_NUBE)) {
    QSqlDatabase dbNube = QSqlDatabase::database(SyncManager::CONEXION_NUBE);
    if (dbNube.isValid() && dbNube.isOpen() && buscarEn(dbNube))
      return true;
  }
  return false;
}

/**
 * @brief Devuelve el mapa `wc_order_id -> nticket` combinando local y nube.
 */
QHash<int, QString> baseDatos::obtenerPedidosWebImportados(QSqlDatabase dbLocal) {
  QHash<int, QString> mapa;
  auto cargarDe = [&mapa](QSqlDatabase db) {
    if (!db.isValid() || !db.isOpen())
      return;
    QSqlQuery q(db);
    if (q.exec("SELECT wc_order_id, nticket FROM wc_pedidos_importados")) {
      while (q.next()) {
        const int id = q.value(0).toInt();
        const QString tk = q.value(1).toString().trimmed();
        if (id > 0 && !mapa.contains(id)) {
          mapa.insert(id, tk);
        }
      }
    }
  };

  cargarDe(dbLocal);
  if (QSqlDatabase::contains(SyncManager::CONEXION_NUBE)) {
    QSqlDatabase dbNube = QSqlDatabase::database(SyncManager::CONEXION_NUBE);
    if (dbNube.isValid() && dbNube.isOpen()) {
      cargarDe(dbNube);
    }
  }
  return mapa;
}

/**
 * @brief Recupera los datos de pedido web asociados a un ticket/factura concreto.
 */
DatosPedidoWebTicket baseDatos::obtenerPedidoWebPorTicket(QSqlDatabase dbLocal,
                                                          const QString &nTicket) {
  DatosPedidoWebTicket res;
  const QString tk = nTicket.trimmed();
  if (tk.isEmpty())
    return res;

  auto buscarEn = [&tk, &res](QSqlDatabase db) -> bool {
    if (!db.isValid() || !db.isOpen())
      return false;
    QSqlQuery q(db);
    q.prepare(
        "SELECT wc_order_id, wc_order_number, nticket, id_cliente, fecha_pedido, "
        "total_web, metodo_pago_web, envio_texto, estado_wc_final "
        "FROM wc_pedidos_importados WHERE nticket = ? LIMIT 1");
    q.addBindValue(tk);
    if (q.exec() && q.next()) {
      res.wcOrderId = q.value(0).toInt();
      res.wcOrderNumber = q.value(1).toString().trimmed();
      res.nticket = q.value(2).toString().trimmed();
      res.idCliente = q.value(3).toInt();
      const QDate f = q.value(4).toDate();
      res.fechaPedido = f.isValid()
                            ? f.toString(QStringLiteral("yyyy-MM-dd"))
                            : q.value(4).toString().left(10);
      res.totalWeb = q.value(5).toDouble();
      res.metodoPagoWeb = q.value(6).toString().trimmed();
      res.envioTexto = q.value(7).toString().trimmed();
      res.estadoWcFinal = q.value(8).toString().trimmed();
      return (res.wcOrderId > 0);
    }
    return false;
  };

  if (buscarEn(dbLocal))
    return res;

  if (QSqlDatabase::contains(SyncManager::CONEXION_NUBE)) {
    QSqlDatabase dbNube = QSqlDatabase::database(SyncManager::CONEXION_NUBE);
    if (dbNube.isValid() && dbNube.isOpen()) {
      buscarEn(dbNube);
    }
  }
  return res;
}

namespace {

struct ColInfoCliente {
  QString dataType;
  qint64 maxLength = 0;
  QString columnDefault;
  QString extra;
  QString isNullable;
};

struct ColAmpliarDef {
  const char *nombre;
  qint64 maxLen;
  const char *definicionSql;
  bool limpiarNullAVacio;
};

struct ColNuevaClienteDef {
  const char *nombre;
  const char *definicionSql;
};

const ColAmpliarDef kColumnasAmpliarClientes[] = {
    {"nombre", 60, "VARCHAR(60) NULL DEFAULT NULL", false},
    {"apellidos", 100, "VARCHAR(100) NULL DEFAULT NULL", false},
    {"direccion", 150, "VARCHAR(150) NULL DEFAULT NULL", false},
    {"cp", 10, "VARCHAR(10) NULL DEFAULT NULL", false},
    {"localidad", 60, "VARCHAR(60) NULL DEFAULT NULL", false},
    {"provincia", 60, "VARCHAR(60) NULL DEFAULT NULL", false},
    {"nif", 20, "VARCHAR(20) NULL DEFAULT NULL", false},
    {"telefono", 25, "VARCHAR(25) NOT NULL DEFAULT ''", true},
    {"telefono2", 25, "VARCHAR(25) NOT NULL DEFAULT ''", true},
    {"mail", 100, "VARCHAR(100) NULL DEFAULT NULL", false},
};

const ColNuevaClienteDef kColumnasNuevasClientes[] = {
    {"pais", "VARCHAR(2) NOT NULL DEFAULT 'ES'"},
    {"origen_web", "TINYINT(1) NOT NULL DEFAULT 0"},
    {"envio_nombre", "VARCHAR(100) NULL DEFAULT NULL"},
    {"envio_direccion", "VARCHAR(150) NULL DEFAULT NULL"},
    {"envio_cp", "VARCHAR(10) NULL DEFAULT NULL"},
    {"envio_localidad", "VARCHAR(60) NULL DEFAULT NULL"},
    {"envio_provincia", "VARCHAR(60) NULL DEFAULT NULL"},
    {"envio_pais", "VARCHAR(2) NULL DEFAULT NULL"},
    {"envio_telefono", "VARCHAR(25) NULL DEFAULT NULL"},
    {"wc_customer_id", "INT(11) NULL DEFAULT NULL"},
};

QHash<QString, ColInfoCliente> leerMetadatosClientes(QSqlDatabase db, bool *okOut) {
  QHash<QString, ColInfoCliente> cols;
  QSqlQuery q(db);
  const bool ok = q.exec(
      "SELECT COLUMN_NAME, DATA_TYPE, CHARACTER_MAXIMUM_LENGTH, "
      "COLUMN_DEFAULT, EXTRA, IS_NULLABLE "
      "FROM information_schema.columns "
      "WHERE table_schema = DATABASE() AND table_name = 'clientes'");
  if (okOut)
    *okOut = ok;
  if (!ok) {
    qWarning() << "No se pudieron consultar columnas de clientes:"
               << q.lastError().text();
    return cols;
  }
  while (q.next()) {
    ColInfoCliente info;
    info.dataType = q.value(1).toString().toLower();
    info.maxLength = q.value(2).isNull() ? 0 : q.value(2).toLongLong();
    info.columnDefault = q.value(3).isNull() ? QString() : q.value(3).toString().toLower();
    info.extra = q.value(4).isNull() ? QString() : q.value(4).toString().toLower();
    info.isNullable = q.value(5).toString().toUpper();
    cols.insert(q.value(0).toString().toLower(), info);
  }
  return cols;
}

bool existeIndiceClientes(QSqlDatabase db, const QString &nombreIndice) {
  QSqlQuery q(db);
  q.prepare("SELECT COUNT(*) FROM information_schema.statistics "
            "WHERE table_schema = DATABASE() AND table_name = 'clientes' "
            "AND index_name = ?");
  q.addBindValue(nombreIndice);
  return (q.exec() && q.next() && q.value(0).toInt() > 0);
}

QVariant textoOpcionalNullable(const QString &texto, int maxLen = -1) {
  QString limpio = texto.trimmed();
  if (limpio.isEmpty())
    return QVariant(QMetaType(QMetaType::QString));
  if (maxLen > 0 && limpio.length() > maxLen)
    limpio = limpio.left(maxLen);
  return limpio;
}

} // namespace

void baseDatos::asegurarColumnasOnlineClientes(QSqlDatabase db) {
  if (!db.isValid() || !db.isOpen())
    return;

  bool okMeta = false;
  const QHash<QString, ColInfoCliente> existentes = leerMetadatosClientes(db, &okMeta);
  if (!okMeta || existentes.isEmpty())
    return;

  // Helper para ejecutar un saneo puntual de NULLs sin disparar triggers de sync
  auto sanearNullsSinSync = [&db](const QString &sqlUpdate) {
    QSqlQuery q(db);
    q.exec("SET @prev_skip_sync_cli = @skip_sync");
    q.exec("SET @skip_sync = 1");
    if (!q.exec(sqlUpdate)) {
      qWarning() << "Aviso saneando NULLs en clientes:" << q.lastError().text();
    }
    q.exec("SET @skip_sync = @prev_skip_sync_cli");
  };

  // 1. Ampliar longitudes existentes sin cambiar nombres ni orden de columnas
  for (const auto &col : kColumnasAmpliarClientes) {
    const QString nombreCol = QString::fromLatin1(col.nombre);
    if (!existentes.contains(nombreCol))
      continue;
    const ColInfoCliente &info = existentes.value(nombreCol);
    if (info.dataType == QLatin1String("varchar") && info.maxLength >= col.maxLen)
      continue;

    if (col.limpiarNullAVacio) {
      QSqlQuery qNull(db);
      if (qNull.exec(QString("SELECT COUNT(*) FROM `clientes` WHERE `%1` IS NULL").arg(nombreCol)) &&
          qNull.next() && qNull.value(0).toInt() > 0) {
        sanearNullsSinSync(QString("UPDATE `clientes` SET `%1` = '' WHERE `%1` IS NULL").arg(nombreCol));
      }
    }

    QSqlQuery qAlter(db);
    const QString sql = QString("ALTER TABLE `clientes` MODIFY COLUMN `%1` %2")
                            .arg(nombreCol, QString::fromLatin1(col.definicionSql));
    if (!qAlter.exec(sql)) {
      qWarning() << "Error ampliando columna" << nombreCol
                 << "en clientes:" << qAlter.lastError().text();
    }
  }

  // 2. Asegurar updated_at con DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP
  if (existentes.contains(QStringLiteral("updated_at"))) {
    const ColInfoCliente &infoUpd = existentes.value(QStringLiteral("updated_at"));
    const bool tieneDefault = infoUpd.columnDefault.contains(QLatin1String("current_timestamp"));
    const bool tieneOnUpdate = infoUpd.extra.contains(QLatin1String("on update current_timestamp"));
    if (!tieneDefault || !tieneOnUpdate) {
      QSqlQuery qNullUpd(db);
      if (qNullUpd.exec("SELECT COUNT(*) FROM `clientes` WHERE `updated_at` IS NULL") &&
          qNullUpd.next() && qNullUpd.value(0).toInt() > 0) {
        sanearNullsSinSync(
            "UPDATE `clientes` SET `updated_at` = CURRENT_TIMESTAMP WHERE `updated_at` IS NULL");
      }
      QSqlQuery qAlterUpd(db);
      if (!qAlterUpd.exec("ALTER TABLE `clientes` MODIFY COLUMN `updated_at` "
                          "TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP "
                          "ON UPDATE CURRENT_TIMESTAMP")) {
        qWarning() << "Error actualizando columna updated_at en clientes:"
                   << qAlterUpd.lastError().text();
      }
    }
  }

  // 3. Añadir SIEMPRE AL FINAL las nuevas columnas de tienda online (WooCommerce)
  for (const auto &col : kColumnasNuevasClientes) {
    const QString nombreCol = QString::fromLatin1(col.nombre);
    if (!existentes.contains(nombreCol)) {
      QSqlQuery qAlter(db);
      const QString sql = QString("ALTER TABLE `clientes` ADD COLUMN IF NOT EXISTS `%1` %2")
                              .arg(nombreCol, QString::fromLatin1(col.definicionSql));
      if (!qAlter.exec(sql)) {
        qWarning() << "Error añadiendo columna online" << nombreCol
                   << "en clientes:" << qAlter.lastError().text();
      }
    }
  }

  // 4. Asegurar índice en wc_customer_id para búsquedas rápidas de enlace WooCommerce
  const QString nombreIdx = QStringLiteral("idx_clientes_wc_customer_id");
  if (!existeIndiceClientes(db, nombreIdx)) {
    QSqlQuery qIdx(db);
    if (!qIdx.exec("ALTER TABLE `clientes` ADD INDEX `idx_clientes_wc_customer_id` (`wc_customer_id`)")) {
      qWarning() << "Error creando índice" << nombreIdx
                 << "en clientes:" << qIdx.lastError().text();
    }
  }
}

QStringList baseDatos::verificarEsquemaClientes(QSqlDatabase db) {
  QStringList discrepancias;
  if (!db.isValid() || !db.isOpen()) {
    discrepancias << QStringLiteral("Conexión de base de datos no disponible.");
    return discrepancias;
  }

  bool okMeta = false;
  const QHash<QString, ColInfoCliente> existentes = leerMetadatosClientes(db, &okMeta);
  if (!okMeta) {
    discrepancias << QStringLiteral("No se pudo consultar information_schema.columns para 'clientes'.");
    return discrepancias;
  }
  if (existentes.isEmpty()) {
    discrepancias << QStringLiteral("La tabla 'clientes' no existe o no devolvió columnas.");
    return discrepancias;
  }

  for (const auto &col : kColumnasAmpliarClientes) {
    const QString nombreCol = QString::fromLatin1(col.nombre);
    if (!existentes.contains(nombreCol)) {
      discrepancias << QStringLiteral("Falta columna '%1'").arg(nombreCol);
      continue;
    }
    const ColInfoCliente &info = existentes.value(nombreCol);
    if (info.dataType != QLatin1String("varchar") || info.maxLength < col.maxLen) {
      discrepancias << QStringLiteral("Columna '%1' es %2(%3), se esperaba VARCHAR(%4)")
                           .arg(nombreCol, info.dataType.toUpper())
                           .arg(info.maxLength)
                           .arg(col.maxLen);
    }
  }

  if (!existentes.contains(QStringLiteral("updated_at"))) {
    discrepancias << QStringLiteral("Falta columna 'updated_at'");
  } else {
    const ColInfoCliente &infoUpd = existentes.value(QStringLiteral("updated_at"));
    if (!infoUpd.columnDefault.contains(QLatin1String("current_timestamp")) ||
        !infoUpd.extra.contains(QLatin1String("on update current_timestamp"))) {
      discrepancias << QStringLiteral(
          "Columna 'updated_at' sin DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP");
    }
  }

  for (const auto &col : kColumnasNuevasClientes) {
    const QString nombreCol = QString::fromLatin1(col.nombre);
    if (!existentes.contains(nombreCol)) {
      discrepancias << QStringLiteral("Falta nueva columna online '%1'").arg(nombreCol);
    }
  }

  if (!existeIndiceClientes(db, QStringLiteral("idx_clientes_wc_customer_id"))) {
    discrepancias << QStringLiteral("Falta índice 'idx_clientes_wc_customer_id' en clientes.wc_customer_id");
  }

  return discrepancias;
}

DatosOnlineCliente baseDatos::extraerDatosOnlineCliente(const QSqlRecord &rec) {
  DatosOnlineCliente d;
  if (rec.isEmpty())
    return d;

  auto leerTexto = [&rec](const char *col) -> QString {
    const int idx = rec.indexOf(col);
    if (idx < 0 || rec.value(idx).isNull())
      return QString();
    return rec.value(idx).toString().trimmed();
  };

  const QString paisLeido = leerTexto("pais").toUpper();
  d.pais = paisLeido.isEmpty() ? QStringLiteral("ES") : paisLeido.left(2);
  const int idxOrigen = rec.indexOf("origen_web");
  d.origenWeb = (idxOrigen >= 0 && !rec.value(idxOrigen).isNull())
                    ? (rec.value(idxOrigen).toInt() != 0)
                    : false;
  d.envioNombre = leerTexto("envio_nombre");
  d.envioDireccion = leerTexto("envio_direccion");
  d.envioCp = leerTexto("envio_cp");
  d.envioLocalidad = leerTexto("envio_localidad");
  d.envioProvincia = leerTexto("envio_provincia");
  d.envioPais = leerTexto("envio_pais").toUpper().left(2);
  d.envioTelefono = leerTexto("envio_telefono");
  const int idxWc = rec.indexOf("wc_customer_id");
  if (idxWc >= 0 && !rec.value(idxWc).isNull()) {
    const int val = rec.value(idxWc).toInt();
    d.wcCustomerId = val > 0 ? val : 0;
  }
  return d;
}

bool baseDatos::guardarDatosConexion(QString host, QString puerto,
                                     QString baseDatos, QString usuario,
                                     QString clave) {
  QSqlQuery consulta(QSqlDatabase::database(conf->getConexionLocal()));
  consulta.prepare("UPDATE configBase SET servidor =? , puerto =?, baseDatos "
                   "=? , usuario =? , "
                   "clave =? WHERE id=1");
  consulta.bindValue(0, host);
  consulta.bindValue(1, puerto.toInt());
  consulta.bindValue(2, baseDatos);
  consulta.bindValue(3, usuario);
  consulta.bindValue(4, clave);
  if (!consulta.exec()) {
    QMessageBox mensaje;
    mensaje.setText("No se han podido guardar los datos" +
                    consulta.lastError().text());
    mensaje.setWindowTitle("Error");
    mensaje.exec();
    return false;
  }
  return true;
}

QStringList baseDatos::datosConexion() {
  QSqlQuery consulta(QSqlDatabase::database(conf->getConexionLocal()));
  consulta.exec("SELECT * FROM configBase");
  consulta.first();
  QStringList datos;
  datos.clear();
  qDebug() << consulta.size();
  for (int i = 1; i < 6; ++i) {
    datos.append(consulta.value(i).toString());
  }
  return datos;
}
bool baseDatos::guardarDatosConexionMaster(QString host, QString puerto,
                                           QString baseDatos, QString usuario,
                                           QString clave) {
  QSqlQuery consulta(QSqlDatabase::database(conf->getConexionLocal()));
  consulta.prepare("UPDATE configMaster SET servidor =? , puerto =?, baseDatos "
                   "=? , usuario =? , "
                   "clave =? WHERE id=1");
  consulta.bindValue(0, host);
  consulta.bindValue(1, puerto.toInt());
  consulta.bindValue(2, baseDatos);
  consulta.bindValue(3, usuario);
  consulta.bindValue(4, clave);
  if (!consulta.exec()) {
    QMessageBox mensaje;
    mensaje.setText("No se han podido guardar los datos" +
                    consulta.lastError().text());
    mensaje.setWindowTitle("Error");
    mensaje.exec();
    return false;
  }
  return true;
}

QStringList baseDatos::datosConexionMaster() {
  QSqlQuery consulta(QSqlDatabase::database(conf->getConexionLocal()));
  consulta.exec("SELECT * FROM configMaster");
  consulta.first();
  QStringList datos;
  datos.clear();
  qDebug() << consulta.size();
  for (int i = 1; i < 6; ++i) {
    datos.append(consulta.value(i).toString());
  }
  return datos;
}

QStringList baseDatos::datosConexionLocal() {
  // Recupera los datos de conexión de la tienda marcada como local.
  // El QStringList devuelto tiene el siguiente orden:
  //   [0] nombre, [1] ip, [2] usuario, [3] password, [4] baseDatos, [5] puerto
  // Primero busca por la bandera local=1; si no, busca por IP de loopback como
  // fallback.
  QSqlQuery consulta(QSqlDatabase::database(conf->getConexionLocal()));
  consulta.exec("SELECT nombre , ip , usuario , password , baseDatos , "
                "COALESCE(puerto, 3306) AS puerto FROM tiendas "
                "WHERE local = 1 OR ip IN ('localhost','127.0.0.1','::1') "
                "ORDER BY local DESC LIMIT 1");
  consulta.first();
  QStringList datos;
  datos.clear();
  if (!consulta.isValid()) {
    return datos;
  }

  qDebug() << consulta.size();
  for (int i = 0; i < 6; ++i) {
    datos.append(consulta.value(i).toString());
  }
  return datos;
}
bool baseDatos::base_datos_abierta() { return false; }

QSqlQuery baseDatos::usuarios(QSqlDatabase db) {
  if (db.isOpen()) {
    QSqlQuery consulta(db);
    consulta.exec("SELECT * FROM usuarios");
    return consulta;
  }

  return QSqlQuery();
}

QSqlQuery baseDatos::fpago(QSqlDatabase db) {
  if (db.isOpen()) {
    QSqlQuery consulta(db);
    consulta.exec("SELECT * FROM fpago");
    return consulta;
  }
  qDebug() << "Formas de pago no accesibles";
  return QSqlQuery();
}

QSqlDatabase baseDatos::conexion() {
  if (db.isValid()) {
    return db;
  }
  qDebug() << "Sin conexion";

  return QSqlDatabase();
}

QSqlRecord baseDatos::consulta_producto(QString nombreConnexion, QString cod) {
  QSqlRecord registro;
  QSqlDatabase dbQuery = QSqlDatabase::database(nombreConnexion);
  
  if (dbQuery.isOpen()) {
    QSqlQuery consulta(dbQuery);
    consulta.prepare("SELECT * FROM articulos WHERE cod = ?");
    consulta.bindValue(0, cod);
    if (consulta.exec() && consulta.first()) {
      registro = consulta.record();
      
      // Si se usan precios locales, buscar excepción en la conexión "DB" (precios_tienda no se sincroniza)
      if (conf->getUsarPreciosLocales()) {
          QSqlQuery qLocal(QSqlDatabase::database(conf->getConexionLocal()));
          qLocal.prepare("SELECT pvp, precio_venta FROM precios_tienda WHERE cod_articulo = ?");
          qLocal.bindValue(0, cod);
          if (qLocal.exec() && qLocal.next()) {
            registro.setValue("pvp", qLocal.value("pvp"));
            registro.setValue("precio_venta", qLocal.value("precio_venta"));
          }
      }
    }
  }
  return registro;
}

QSqlQuery baseDatos::buscarProducto(QSqlDatabase db, QString tabla,
                                    QString nombre) {
  if (db.isOpen()) {
    QSqlQuery consulta(db);
    // consulta.exec("SELECT * FROM "+tabla+" WHERE descripcion LIKE
    // '%"+nombre+"%' ORDER BY descripcion");
    QString pvpQuery = conf->getUsarPreciosLocales() 
        ? "IF(pt.pvp IS NOT NULL, pt.pvp, articulos.pvp)" 
        : "articulos.pvp";

    // Permite encontrar el producto tanto por descripción como por su código principal
    // o por cualquiera de sus códigos auxiliares registrados en codaux.
    QString sql = QString(
        "SELECT articulos.cod, articulos.descripcion, %1 as pvp, articulos.iva, "
        "0 as stock, articulos.min, articulos.max, 0 as pendientes_pedido, "
        "0 as encargados, articulos.ultima_venta, articulos.ultimo_pedido, "
        "articulos.familia, articulos.precio_compra, articulos.fabricante, articulos.foto, "
        "articulos.notas, articulos.formato, articulos.cantformato, "
        "SUM(lotes.cantidad) as stock_total, MIN(lotes.fecha) as fecha_caducidad "
        "FROM articulos "
        "LEFT JOIN lotes ON articulos.cod = lotes.ean "
        "LEFT JOIN precios_tienda pt ON articulos.cod = pt.cod_articulo "
        "WHERE articulos.descripcion LIKE ? "
        "OR articulos.cod LIKE ? "
        "OR EXISTS (SELECT 1 FROM codaux ca WHERE ca.cod = articulos.cod AND ca.aux LIKE ?) "
        "GROUP BY articulos.cod").arg(pvpQuery);

    const QString patron = "%" + nombre.trimmed() + "%";
    consulta.prepare(sql);
    consulta.bindValue(0, patron);
    consulta.bindValue(1, patron);
    consulta.bindValue(2, patron);
    if (!consulta.exec()) {
      qDebug() << "buscarProducto:" << consulta.lastError().text();
    }
    return consulta;
  }
  return QSqlQuery();
}

// Realiza una búsqueda inteligente multitérmino priorizando el campo notas y la descripción del artículo
// Optimizada para alto rendimiento en equipos de bajos recursos (elimina GROUP BY masivo y añade LIMIT)
QSqlQuery baseDatos::buscarPorNotas(QSqlDatabase db, QString texto) {
  if (db.isOpen()) {
    QSqlQuery consulta(db);
    QString pvpQuery = conf->getUsarPreciosLocales() 
        ? "IF(pt.pvp IS NOT NULL, pt.pvp, articulos.pvp)" 
        : "articulos.pvp";

    // Dividir el texto introducido por el usuario en palabras clave separadas por espacios
    QStringList palabras = texto.trimmed().split(QRegularExpression("\\s+"), Qt::SkipEmptyParts);
    QStringList condiciones;
    QStringList valores;

    // Generar la cláusula WHERE requiriendo que cada palabra clave coincida en notas, descripción o código
    // SEC: los valores se pasan como parámetros enlazados (nunca se concatenan en el SQL)
    for (QString palabra : palabras) {
      condiciones.append("(articulos.notas LIKE ? OR articulos.descripcion LIKE ? OR articulos.cod LIKE ?)");
      for (int i = 0; i < 3; ++i) {
        valores.append("%" + palabra + "%");
      }
    }

    QString clFiltro = condiciones.isEmpty() ? "" : "WHERE " + condiciones.join(" AND ");

    // Optimización SQL: Se reemplaza el LEFT JOIN + GROUP BY masivo por subconsultas directas indexadas sobre la tabla lotes,
    // ejecutadas únicamente sobre las filas filtradas, y se limita el resultado a 150 registros para velocidad óptima.
    QString sql = QString(
        "SELECT articulos.cod, articulos.descripcion, %1 as pvp, articulos.iva, "
        "0 as stock, articulos.min, articulos.max, 0 as pendientes_pedido, "
        "0 as encargados, articulos.ultima_venta, articulos.ultimo_pedido, "
        "articulos.familia, articulos.precio_compra, articulos.fabricante, articulos.foto, "
        "articulos.notas, articulos.formato, articulos.cantformato, "
        "(SELECT COALESCE(SUM(cantidad), 0) FROM lotes WHERE ean = articulos.cod) as stock_total, "
        "(SELECT MIN(fecha) FROM lotes WHERE ean = articulos.cod) as fecha_caducidad "
        "FROM articulos "
        "LEFT JOIN precios_tienda pt ON articulos.cod = pt.cod_articulo "
        "%2 "
        "ORDER BY articulos.descripcion "
        "LIMIT 150").arg(pvpQuery, clFiltro);

    consulta.prepare(sql);
    for (int i = 0; i < valores.size(); ++i) {
      consulta.bindValue(i, valores.at(i));
    }
    if (!consulta.exec()) {
      qDebug() << "buscarPorNotas:" << consulta.lastError().text();
    }
    return consulta;
  }
  return QSqlQuery();
}

bool baseDatos::insertarUsuario(QSqlDatabase db, QStringList datos) {
  QSqlQuery consulta(db);

  // SEC-02: Comprobar de forma dinámica si la columna 'salt' existe en la tabla usuarios.
  bool tieneSalt = false;
  QSqlQuery checkCol(db);
  if (checkCol.exec("SHOW COLUMNS FROM usuarios LIKE 'salt'")) {
      tieneSalt = checkCol.next();
  }

  QString claveFinal = datos.at(11);
  QString saltFinal = "";

  if (tieneSalt) {
      // Generar un salt seguro de 16 bytes y hashear la clave.
      saltFinal = HashUtil::generarSalt();
      claveFinal = HashUtil::hashPassword(claveFinal, saltFinal);
  }

  if (tieneSalt) {
      consulta.prepare(
          "INSERT INTO usuarios (id , nombre , apellido , direccion , localidad , "
          "provincia , cp , tlfn , nif , mail , usuario , clave , notas , rol , "
          "foto, salt) "
          "VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)");
  } else {
      consulta.prepare(
          "INSERT INTO usuarios (id , nombre , apellido , direccion , localidad , "
          "provincia , cp , tlfn , nif , mail , usuario , clave , notas , rol , "
          "foto) "
          "VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)");
  }

  consulta.bindValue(0, datos.at(0).toInt());
  consulta.bindValue(1, datos.at(1));
  consulta.bindValue(2, datos.at(2));
  consulta.bindValue(3, datos.at(3));
  consulta.bindValue(4, datos.at(4));
  consulta.bindValue(5, datos.at(5));
  consulta.bindValue(6, datos.at(6));
  consulta.bindValue(7, datos.at(7));
  consulta.bindValue(8, datos.at(8));
  consulta.bindValue(9, datos.at(9));
  consulta.bindValue(10, datos.at(10));
  consulta.bindValue(11, claveFinal);
  consulta.bindValue(12, datos.at(12));
  consulta.bindValue(13, datos.at(13).toInt());
  consulta.bindValue(14, datos.at(14));

  if (tieneSalt) {
      consulta.bindValue(15, saltFinal);
  }

  if (!consulta.exec()) {
    return false;
  } else {
    return true;
  }
}

/*Funcion para consultar una tabla
 *recibe la base de datos
 *       el nombre de una tabla
 *      el nombre el campo a consultar
 *      el dato a consultar
 *
 *y devuelve el registro 0 de la tabla
 *normalmente el "id" o codigo desde
 *una tabla del formulario
 *buscarproducto.ui
 *
 */

QSqlQuery baseDatos::buscarEnTabla(QSqlDatabase db, QString tabla,
                                   QString campo, QString dato) {
  if (db.isOpen()) {
    QSqlQuery consulta(db);
    // SEC: validar que tabla y campo sean identificadores simples (whitelist)
    // y enlazar el dato como parámetro para evitar inyección SQL.
    static const QRegularExpression reId("^[A-Za-z_][A-Za-z0-9_]*$");
    if (!reId.match(tabla).hasMatch() || !reId.match(campo).hasMatch()) {
      qWarning() << "buscarEnTabla: identificador no válido:"
                 << tabla << campo;
      return QSqlQuery();
    }
    consulta.prepare("SELECT * FROM `" + tabla + "` WHERE `" + campo +
                     "` LIKE ?");
    consulta.bindValue(0, "%" + dato + "%");
    if (!consulta.exec()) {
      qDebug() << "buscarEnTabla:" << consulta.lastError().text();
    }
    return consulta;
  }
  qDebug() << "buscarEnTabla: base de datos no abierta";

  return QSqlQuery();
}

bool baseDatos::modificarUsuaruio(QSqlDatabase db, QStringList datos,
                                  QString dato) {
  QSqlQuery consulta(db);

  // SEC-02: Comprobar de forma dinámica si la columna 'salt' existe en la tabla usuarios.
  bool tieneSalt = false;
  QSqlQuery checkCol(db);
  if (checkCol.exec("SHOW COLUMNS FROM usuarios LIKE 'salt'")) {
      tieneSalt = checkCol.next();
  }

  QString claveFinal = datos.at(11);
  QString saltFinal = "";
  bool actualizarSalt = false;

  if (tieneSalt) {
      // Si la clave NO es un hash SHA-256 válido, significa que es texto plano y se está modificando.
      if (!HashUtil::esHashSHA256(claveFinal)) {
          saltFinal = HashUtil::generarSalt();
          claveFinal = HashUtil::hashPassword(claveFinal, saltFinal);
          actualizarSalt = true;
      }
  }

  if (tieneSalt && actualizarSalt) {
      consulta.prepare(
          "UPDATE usuarios SET id =?, nombre=? , apellido=? , direccion=? , "
          "localidad=? "
          ", provincia=? , cp=? , tlfn=? , nif=? , mail=? , usuario=? , clave=? , "
          "notas=? , rol=? , foto=? , salt=?  WHERE id=?");
  } else {
      consulta.prepare(
          "UPDATE usuarios SET id =?, nombre=? , apellido=? , direccion=? , "
          "localidad=? "
          ", provincia=? , cp=? , tlfn=? , nif=? , mail=? , usuario=? , clave=? , "
          "notas=? , rol=? , foto=?  WHERE id=?");
  }

  consulta.bindValue(0, datos.at(0).toInt());
  consulta.bindValue(1, datos.at(1));
  consulta.bindValue(2, datos.at(2));
  consulta.bindValue(3, datos.at(3));
  consulta.bindValue(4, datos.at(4));
  consulta.bindValue(5, datos.at(5));
  consulta.bindValue(6, datos.at(6));
  consulta.bindValue(7, datos.at(7));
  consulta.bindValue(8, datos.at(8));
  consulta.bindValue(9, datos.at(9));
  consulta.bindValue(10, datos.at(10));
  consulta.bindValue(11, claveFinal);
  consulta.bindValue(12, datos.at(12));
  consulta.bindValue(13, datos.at(13).toInt());
  consulta.bindValue(14, datos.at(14));

  if (tieneSalt && actualizarSalt) {
      consulta.bindValue(15, saltFinal);
      consulta.bindValue(16, dato.toInt());
  } else {
      consulta.bindValue(15, dato.toInt());
  }

  if (!consulta.exec()) {
    return false;
  } else {
    return true;
  }
}

bool baseDatos::modificarFotoUsusario(QString foto, int id) {
  QSqlQuery consulta(QSqlDatabase::database(conf->getConexionLocal()));
  consulta.prepare("UPDATE usuarios SET foto=? WHERE id =?");
  consulta.bindValue(0, foto);
  consulta.bindValue(1, id);
  if (consulta.exec())
    return true;
  qDebug() << consulta.lastError();
  return false;
}

bool baseDatos::modificarArticulo(QSqlDatabase db, QStringList datos,
                                  QString dato,
                                  const DatosOnlineArticulo *datosOnline) {
  QSqlQuery consulta(db);
  if (datosOnline != nullptr) {
    consulta.prepare(
        "UPDATE articulos SET cod = ? , descripcion = ? , pvp = ? , "
        "iva = ? , min = ? , max = ? , "
        "ultima_venta = ? , ultimo_pedido = ? , "
        "familia = ? , precio_compra = ? , fabricante = ? , foto = ? , "
        "notas = ? , formato = ? , cantformato = ? , "
        "disponible_online = ? , descuento_online = ? , precio_online = ? , "
        "nombre_online = ? , descripcion_online = ? , peso_gramos = ? , "
        "stock_minimo_online = ? , fecha_inicio_oferta = ? , fecha_fin_oferta = ? , "
        "destacado_online = ? , solo_recogida_tienda = ? , envio_frio = ? , "
        "permitir_sin_stock = ? "
        "WHERE cod = ?");
  } else {
    consulta.prepare("UPDATE articulos SET cod = ? , descripcion = ? , pvp = ? , "
                     "iva = ? , min = ? , max = ? , "
                     "ultima_venta = ? , ultimo_pedido = ? , "
                     "familia = ? , precio_compra = ? , fabricante = ? , foto "
                     "= ? , notas = ? , formato = ? , "
                     "cantformato = ? WHERE cod = ?");
  }
  consulta.bindValue(0, datos.at(0));
  consulta.bindValue(1, datos.at(1));
  consulta.bindValue(2, datos.at(2).toDouble());
  consulta.bindValue(3, datos.at(3).toInt());
  consulta.bindValue(4, datos.at(5).toInt()); // min (antes era 5)
  consulta.bindValue(5, datos.at(6).toInt()); // max (antes era 6)
  consulta.bindValue(6, datos.at(9));         // ultima_venta (antes era 9)
  consulta.bindValue(7, datos.at(10));        // ultimo_pedido (antes era 10)
  consulta.bindValue(8, datos.at(11).toInt());
  consulta.bindValue(9, datos.at(12).toDouble());
  consulta.bindValue(10, datos.at(13).toInt());
  consulta.bindValue(11, datos.at(14));
  consulta.bindValue(12, datos.at(15));
  consulta.bindValue(13, datos.at(16));
  consulta.bindValue(14, datos.at(17).toDouble());
  if (datosOnline != nullptr) {
    consulta.bindValue(15, datosOnline->disponibleOnline ? 1 : 0);
    consulta.bindValue(16, datosOnline->descuentoOnline);
    consulta.bindValue(17, datosOnline->precioOnline > 0.0
                               ? QVariant(datosOnline->precioOnline)
                               : QVariant());
    consulta.bindValue(18, datosOnline->nombreOnline.trimmed().isEmpty()
                               ? QVariant()
                               : QVariant(datosOnline->nombreOnline.trimmed()));
    consulta.bindValue(19, datosOnline->descripcionOnline.trimmed().isEmpty()
                               ? QVariant()
                               : QVariant(datosOnline->descripcionOnline));
    consulta.bindValue(20, datosOnline->pesoGramos);
    consulta.bindValue(21, datosOnline->stockMinimoOnline);
    consulta.bindValue(22, datosOnline->fechaInicioOferta.trimmed().isEmpty()
                               ? QVariant()
                               : QVariant(datosOnline->fechaInicioOferta.trimmed()));
    consulta.bindValue(23, datosOnline->fechaFinOferta.trimmed().isEmpty()
                               ? QVariant()
                               : QVariant(datosOnline->fechaFinOferta.trimmed()));
    consulta.bindValue(24, datosOnline->destacadoOnline ? 1 : 0);
    consulta.bindValue(25, datosOnline->soloRecogidaTienda ? 1 : 0);
    consulta.bindValue(26, datosOnline->envioFrio ? 1 : 0);
    consulta.bindValue(27, datosOnline->permitirSinStock ? 1 : 0);
    consulta.bindValue(28, dato);
  } else {
    consulta.bindValue(15, dato);
  }

  qDebug() << db.lastError().text();
  qDebug() << consulta.lastError();
  if (!consulta.exec()) {
    return false;
  } else {
    db.commit(); // QSqlDatabase::database().commit();
    return true;
  }
}

bool baseDatos::insertarArticulo(QSqlDatabase db, QStringList datos,
                                 const DatosOnlineArticulo *datosOnline) {
  // Validar que los datos recibidos no estén vacíos y que el código (primer elemento) no sea nulo o vacío
  if (datos.isEmpty() || datos.at(0).trimmed().isEmpty()) {
    qDebug() << "Error: Se intentó insertar un artículo sin código.";
    return false;
  }

  qDebug() << datos;
  QSqlQuery consulta(db);
  if (datosOnline != nullptr) {
    consulta.prepare(
        "INSERT INTO articulos (cod, descripcion, pvp, iva, min, max, "
        "ultima_venta, ultimo_pedido, familia, "
        "precio_compra, fabricante, foto, notas, formato, cantformato, "
        "disponible_online, descuento_online, precio_online, nombre_online, "
        "descripcion_online, peso_gramos, stock_minimo_online, "
        "fecha_inicio_oferta, fecha_fin_oferta, destacado_online, "
        "solo_recogida_tienda, envio_frio, permitir_sin_stock) "
        "VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)");
  } else {
    consulta.prepare(
        "INSERT INTO articulos (cod, descripcion, pvp, iva, min, max, "
        "ultima_venta, ultimo_pedido, familia, "
        "precio_compra, fabricante, foto, notas, formato, cantformato) "
        "VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)");
  }

  consulta.bindValue(0, datos.at(0));
  consulta.bindValue(1, datos.at(1));
  consulta.bindValue(2, datos.at(2));
  consulta.bindValue(3, datos.at(3));
  consulta.bindValue(4, datos.at(5));  // min
  consulta.bindValue(5, datos.at(6));  // max
  consulta.bindValue(6, datos.at(9));  // ultima_venta
  consulta.bindValue(7, datos.at(10)); // ultimo_pedido
  consulta.bindValue(8, datos.at(11));
  consulta.bindValue(9, datos.at(12));
  consulta.bindValue(10, datos.at(13));
  consulta.bindValue(11, datos.at(14));
  consulta.bindValue(12, datos.at(15));
  consulta.bindValue(13, datos.at(16));
  consulta.bindValue(14, datos.at(17));
  if (datosOnline != nullptr) {
    consulta.bindValue(15, datosOnline->disponibleOnline ? 1 : 0);
    consulta.bindValue(16, datosOnline->descuentoOnline);
    consulta.bindValue(17, datosOnline->precioOnline > 0.0
                               ? QVariant(datosOnline->precioOnline)
                               : QVariant());
    consulta.bindValue(18, datosOnline->nombreOnline.trimmed().isEmpty()
                               ? QVariant()
                               : QVariant(datosOnline->nombreOnline.trimmed()));
    consulta.bindValue(19, datosOnline->descripcionOnline.trimmed().isEmpty()
                               ? QVariant()
                               : QVariant(datosOnline->descripcionOnline));
    consulta.bindValue(20, datosOnline->pesoGramos);
    consulta.bindValue(21, datosOnline->stockMinimoOnline);
    consulta.bindValue(22, datosOnline->fechaInicioOferta.trimmed().isEmpty()
                               ? QVariant()
                               : QVariant(datosOnline->fechaInicioOferta.trimmed()));
    consulta.bindValue(23, datosOnline->fechaFinOferta.trimmed().isEmpty()
                               ? QVariant()
                               : QVariant(datosOnline->fechaFinOferta.trimmed()));
    consulta.bindValue(24, datosOnline->destacadoOnline ? 1 : 0);
    consulta.bindValue(25, datosOnline->soloRecogidaTienda ? 1 : 0);
    consulta.bindValue(26, datosOnline->envioFrio ? 1 : 0);
    consulta.bindValue(27, datosOnline->permitirSinStock ? 1 : 0);
  }
  if (!consulta.exec()) {
    qDebug() << consulta.lastError();
    return false;
  } else {
    qDebug() << "Articulo insertado";
    return true;
  }
}

bool baseDatos::descontarArticulo(QString db, QString cod, int uds) {
  if (uds <= 0) {
    return true;
  }

  QSqlDatabase mdb = QSqlDatabase::database(db);
  QSqlQuery consulta(mdb);

  // NOTA: No se usa SkipSyncGuard aquí para que los cambios en la tabla 'lotes'
  // provocados por ventas en el TPV disparen los triggers sync_lotes_* y
  // encolen la variación de stock incrementalmente hacia stock_tiendas_nube.

  // Seleccionar únicamente lotes con existencias positivas (FIFO por fecha de caducidad)
  // para evitar seleccionar o mezclar lotes negativos pendientes de compensar.
  consulta.prepare("SELECT id, cantidad FROM lotes WHERE ean = ? AND cantidad > 0 "
                   "ORDER BY fecha ASC, id ASC");
  consulta.bindValue(0, cod);
  if (!consulta.exec()) {
    qDebug() << consulta.lastError().text();
    return false;
  }
  if (consulta.first()) {
    int cantActual = consulta.value("cantidad").toInt();
    QString registro = consulta.value("id").toString();

    if (cantActual > uds) {
      consulta.prepare("UPDATE lotes SET cantidad = cantidad - ? WHERE id = ?");
      consulta.bindValue(0, uds);
      consulta.bindValue(1, registro);
      if (consulta.exec()) {
        return true;
      } else {
        qDebug() << consulta.lastError().text();
        return false;
      }
    } else {
      int resta = uds - cantActual;
      consulta.prepare("DELETE FROM lotes WHERE id = ?");
      consulta.bindValue(0, registro);
      if (!consulta.exec()) {
        qDebug() << consulta.lastError().text();
        return false;
      }
      if (resta > 0) {
        return descontarArticulo(db, cod, resta);
      }
      return true;
    }
  } else {
    // No quedan lotes positivos: acumular el déficit en el lote negativo genérico "2000-01-01"
    qDebug() << "No hay lotes positivos de ese artículo, acumulando en 2000-01-01";
    QSqlQuery qNeg(mdb);
    qNeg.prepare("SELECT id FROM lotes WHERE ean = ? AND fecha = '2000-01-01' LIMIT 1");
    qNeg.bindValue(0, cod);
    if (qNeg.exec() && qNeg.next()) {
      QString idLoteNeg = qNeg.value(0).toString();
      QSqlQuery qUp(mdb);
      qUp.prepare("UPDATE lotes SET cantidad = cantidad - ? WHERE id = ?");
      qUp.bindValue(0, uds);
      qUp.bindValue(1, idLoteNeg);
      if (!qUp.exec()) {
        qDebug() << qUp.lastError().text();
        return false;
      }
    } else {
      QSqlQuery qInsNeg(mdb);
      qInsNeg.prepare("INSERT INTO lotes (ean, lote, fecha, cantidad) VALUES (?, '', '2000-01-01', ?)");
      qInsNeg.bindValue(0, cod);
      qInsNeg.bindValue(1, 0 - uds);
      if (!qInsNeg.exec()) {
        qDebug() << qInsNeg.lastError().text();
        return false;
      }
    }
  }

  return true;
}

bool baseDatos::actualizarFechaVentaArticulo(QString nombreConexion,
                                              QString cod, QString fecha) {
  QSqlDatabase db = QSqlDatabase::database(nombreConexion);

  // No sincronizar cambios realizados desde el proceso de venta (TPV)
  // El guard RAII garantiza el reset de @skip_sync en todos los caminos.
  SkipSyncGuard guard(nombreConexion);

  // IMPORTANTE: No iniciar ni confirmar transacción aquí (db.transaction / db.commit),
  // ya que este método se invoca dentro de la transacción global de Tpv::on_btn_cobrar_clicked()
  // y hacer commit aquí rompería la atomicidad del cobro confirmando líneas parciales.
  QSqlQuery consulta(db);
  consulta.prepare("UPDATE articulos SET ultima_venta = ? WHERE cod = ?");
  consulta.bindValue(0, fecha);
  consulta.bindValue(1, cod);

  if (consulta.exec()) {
    return true;
  } else {
    qDebug() << "Error al ejecutar la consulta UPDATE ultima_venta:"
             << consulta.lastError().text();
    return false;
  }
}

bool baseDatos::actualizarArticulosDesdeCompras(QString base,
                                                QStringList datos) {
  QSqlQuery consulta(QSqlDatabase::database(base));
  consulta.prepare("UPDATE articulos SET descripcion = ? , pvp = ? , iva = ? , "
                   "precio_compra = ? "
                   ", ultimo_pedido = ?  WHERE cod = ?");
  consulta.bindValue(0, datos.at(1));
  consulta.bindValue(1, datos.at(2));
  consulta.bindValue(2, datos.at(3));
  consulta.bindValue(3, datos.at(4));
  consulta.bindValue(4, datos.at(5));
  consulta.bindValue(5, datos.at(0));
  if (consulta.exec()) {
    return true;
  }
  qDebug() << consulta.lastError().text();
  return false;
}

bool baseDatos::borrarUsusario(QSqlDatabase db, int dato) {
  QSqlQuery consulta(db);
  consulta.prepare("DELETE FROM usuarios WHERE id = ?");
  consulta.bindValue(0, dato);
  if (!consulta.exec()) {
    return false;
  } else {
    db.commit(); // QSqlDatabase::database().commit();
    return true;
  }
}

bool baseDatos::borrarArticulo(QSqlDatabase db, QString dato) {
  QSqlQuery consulta(db);
  consulta.prepare("DELETE FROM articulos WHERE cod LIKE ?");
  consulta.bindValue(0, dato);
  if (!consulta.exec()) {
    return false;
  } else {
    return true;
  }
}

bool baseDatos::modificarFotoArticulo(QString foto, QString dato) {
  QSqlQuery consulta(QSqlDatabase::database(conf->getConexionLocal()));
  consulta.prepare("UPDATE articulos SET foto=:foto WHERE cod = :c1 OR cod = :c2 OR TRIM(cod) = :c3");
  consulta.bindValue(":foto", foto);
  consulta.bindValue(":c1", dato);
  consulta.bindValue(":c2", dato.trimmed());
  consulta.bindValue(":c3", dato.trimmed());
  bool ok = consulta.exec();
  if (!ok) {
    qDebug() << "Error en modificarFotoArticulo:" << consulta.lastError().text();
  }

  // Si la conexión a la nube está abierta, actualizar también en la nube
  if (QSqlDatabase::contains(SyncManager::CONEXION_NUBE) && QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen()) {
    QSqlQuery qNube(QSqlDatabase::database(SyncManager::CONEXION_NUBE));
    qNube.prepare("UPDATE articulos SET foto=:foto WHERE cod = :c1 OR cod = :c2 OR TRIM(cod) = :c3");
    qNube.bindValue(":foto", foto);
    qNube.bindValue(":c1", dato);
    qNube.bindValue(":c2", dato.trimmed());
    qNube.bindValue(":c3", dato.trimmed());
    qNube.exec();
  }

  return ok;
}

bool baseDatos::propagarCambioCodigoArticulo(QString oldCod, QString newCod) {
  oldCod = oldCod.trimmed();
  newCod = newCod.trimmed();
  if (oldCod.isEmpty() || newCod.isEmpty() || oldCod == newCod) {
    return false;
  }

  const QString connLocal = conf ? conf->getConexionLocal() : "DB";
  QSqlDatabase dbLocal = QSqlDatabase::database(connLocal);
  if (!dbLocal.transaction()) {
    qDebug() << "Error al iniciar transaccion para propagar cambio de codigo";
    return false;
  }

  // Usar SkipSyncGuard durante la actualización masiva de tablas históricas para no
  // saturar sync_cola; encolaremos explícitamente el artículo ganador y sync_unificaciones.
  SkipSyncGuard guard(connLocal);

  QSqlQuery q(dbLocal);

  // 1. Obtener la descripción y foto actuales del artículo antes de cambiarlo
  QString descripcion;
  QString fotoActual;
  q.prepare("SELECT descripcion, foto FROM articulos WHERE cod = ?");
  q.addBindValue(oldCod);
  if (q.exec() && q.next()) {
    descripcion = q.value(0).toString();
    fotoActual = q.value(1).toString().trimmed();
  }

  // Comprobar si newCod ya existía como fila independiente en articulos
  bool existeNewCod = false;
  q.prepare("SELECT descripcion, foto FROM articulos WHERE cod = ?");
  q.addBindValue(newCod);
  if (q.exec() && q.next()) {
    existeNewCod = true;
    if (descripcion.isEmpty()) {
      descripcion = q.value(0).toString();
    }
    if (fotoActual.isEmpty()) {
      fotoActual = q.value(1).toString().trimmed();
    }
  }

  // Desactivar temporalmente las restricciones de claves foráneas para poder modificar la PK
  q.exec("SET FOREIGN_KEY_CHECKS = 0;");

  // Actualizar o fusionar la fila maestra en articulos
  if (!existeNewCod) {
    q.prepare("UPDATE articulos SET cod = ? WHERE cod = ?");
    q.addBindValue(newCod);
    q.addBindValue(oldCod);
  } else {
    q.prepare("DELETE FROM articulos WHERE cod = ?");
    q.addBindValue(oldCod);
  }
  if (!q.exec()) {
    qDebug() << "Error actualizando articulos en cambio de código:" << q.lastError().text();
    q.exec("SET FOREIGN_KEY_CHECKS = 1;");
    dbLocal.rollback();
    return false;
  }

  // 2. Actualizar tablas dependientes conservando SIEMPRE la descripción histórica original
  // en tickets, pedidos, entradas y salidas cerradas; solo se actualiza descripción en tablas *_tmp.
  struct Dependencia {
    QString tabla;
    QString colCod;
    QString colDesc;
    bool tienePkSimple; // true si colCod es PK/UNIQUE y puede colisionar si newCod ya tenía fila
  };

  const QList<Dependencia> dependencias = {
      {"lineasticket", "cod", "", false},
      {"lineaspedido", "cod", "", false},
      {"lineaspedido_tmp", "cod", "descripcion", false},
      {"encargos", "cod_articulo", "", false},
      {"encargos_lineas", "cod_articulo", "", false},
      {"precios_tienda", "cod_articulo", "", true},
      {"lotes", "ean", "", false},
      {"etiquetas", "cod", "", false},
      {"codaux", "cod", "", false},
      {"entradaGenero", "cod", "", false},
      {"entradaGenero_tmp", "cod", "descripcion", false},
      {"salidaGenero", "cod", "", false},
      {"salidaGenero_tmp", "cod", "descripcion", false},
      {"historico_stock", "ean", "", false},
      {"historico_precios", "cod_articulo", "", false},
      {"ia_embeddings", "cod", "", true},
      {"lineasticket_tmp", "cod", "descripcion", false}};

  const QStringList tablasExistentes = dbLocal.tables();
  for (const auto &dep : dependencias) {
    if (!tablasExistentes.contains(dep.tabla, Qt::CaseInsensitive)) {
      continue;
    }

    if (dep.tienePkSimple) {
      // Evitar fallo por clave duplicada si tanto oldCod como newCod tenían registro
      q.prepare(QString("UPDATE IGNORE %1 SET %2 = ? WHERE %2 = ?").arg(dep.tabla, dep.colCod));
      q.addBindValue(newCod);
      q.addBindValue(oldCod);
      q.exec();
      q.prepare(QString("DELETE FROM %1 WHERE %2 = ?").arg(dep.tabla, dep.colCod));
      q.addBindValue(oldCod);
      q.exec();
      continue;
    }

    if (dep.colDesc.isEmpty() || descripcion.isEmpty()) {
      // Conservar descripción histórica intacta: solo actualizar código
      q.prepare(QString("UPDATE %1 SET %2 = ? WHERE %2 = ?").arg(dep.tabla, dep.colCod));
      q.addBindValue(newCod);
      q.addBindValue(oldCod);
    } else {
      // Tablas temporales de trabajo (*_tmp): actualizar código y descripción actual
      q.prepare(QString("UPDATE %1 SET %2 = ?, %3 = ? WHERE %2 = ?").arg(dep.tabla, dep.colCod, dep.colDesc));
      q.addBindValue(newCod);
      q.addBindValue(descripcion);
      q.addBindValue(oldCod);
    }

    if (!q.exec()) {
      qDebug() << "Error actualizando" << dep.tabla << ":" << q.lastError().text();
      q.exec("SET FOREIGN_KEY_CHECKS = 1;");
      dbLocal.rollback();
      return false;
    }
  }

  // 3. Si la imagen del artículo se llamaba <oldCod>.<ext>, renombrarla en disco y actualizar articulos.foto
  QString nuevaFotoBD;
  QString rutaVieja = !fotoActual.isEmpty() ? resolverRutaImagen(fotoActual) : QString();
  if (rutaVieja.isEmpty() || !QFile::exists(rutaVieja)) {
    const QString dirImg = devolverDirectorio("imagenes");
    const QStringList exts = {"jpg", "png", "jpeg", "webp"};
    for (const QString &ext : exts) {
      const QString cand = QDir(dirImg).absoluteFilePath(oldCod + "." + ext);
      if (QFile::exists(cand)) {
        rutaVieja = cand;
        break;
      }
    }
  }
  if (!rutaVieja.isEmpty() && QFile::exists(rutaVieja)) {
    QFileInfo fi(rutaVieja);
    if (fi.completeBaseName() == oldCod) {
      const QString nuevoNombreArchivo = newCod + "." + fi.suffix();
      const QString rutaNueva = fi.dir().absoluteFilePath(nuevoNombreArchivo);
      if (!QFile::exists(rutaNueva)) {
        QFile::rename(rutaVieja, rutaNueva);
      }
      if (QFile::exists(rutaNueva)) {
        nuevaFotoBD = fotoActual.startsWith("imagenes/")
                          ? ("imagenes/" + nuevoNombreArchivo)
                          : nuevoNombreArchivo;
        q.prepare("UPDATE articulos SET foto = ? WHERE cod = ?");
        q.addBindValue(nuevaFotoBD);
        q.addBindValue(newCod);
        q.exec();
      }
    }
  }

  // 4. Encolar la subida del nuevo código y registrar la unificación (oldCod -> newCod) para todas las tiendas
  if (tablasExistentes.contains("sync_cola", Qt::CaseInsensitive)) {
    q.prepare("INSERT INTO sync_cola (tabla, id_registro, accion) VALUES ('articulos', ?, 'UPDATE')");
    q.addBindValue(newCod);
    q.exec();
  }
  if (tablasExistentes.contains("sync_unificaciones", Qt::CaseInsensitive)) {
    q.prepare("INSERT INTO sync_unificaciones (tabla, id_perdedor, id_ganador, subido) "
              "VALUES ('articulos', ?, ?, 0) "
              "ON DUPLICATE KEY UPDATE id_ganador = VALUES(id_ganador), subido = 0, fecha = CURRENT_TIMESTAMP");
    q.addBindValue(oldCod);
    q.addBindValue(newCod);
    q.exec();
  }

  q.exec("SET FOREIGN_KEY_CHECKS = 1;");

  if (!dbLocal.commit()) {
    qDebug() << "Error al hacer commit del cambio de codigo";
    dbLocal.rollback();
    return false;
  }

  // 5. Si la conexión con la Nube está abierta, propagar inmediatamente a las tablas *_nube
  if (QSqlDatabase::contains(SyncManager::CONEXION_NUBE) &&
      QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen()) {
    QSqlDatabase dbNube = QSqlDatabase::database(SyncManager::CONEXION_NUBE);
    QSqlQuery qN(dbNube);
    bool existeNewEnNube = false;
    qN.prepare("SELECT COUNT(*) FROM articulos WHERE cod = ?");
    qN.addBindValue(newCod);
    if (qN.exec() && qN.next() && qN.value(0).toInt() > 0) {
      existeNewEnNube = true;
    }
    if (!existeNewEnNube) {
      qN.prepare("UPDATE articulos SET cod = ? WHERE cod = ?");
      qN.addBindValue(newCod);
      qN.addBindValue(oldCod);
      qN.exec();
    } else {
      qN.prepare("DELETE FROM articulos WHERE cod = ?");
      qN.addBindValue(oldCod);
      qN.exec();
    }
    if (!nuevaFotoBD.isEmpty()) {
      qN.prepare("UPDATE articulos SET foto = ? WHERE cod = ?");
      qN.addBindValue(nuevaFotoBD);
      qN.addBindValue(newCod);
      qN.exec();
    }

    const QList<QPair<QString, QString>> tablasNube = {
        {"lineasticket_nube", "cod"},
        {"lineaspedido_nube", "cod"},
        {"salidas_nube", "cod"},
        {"stock_tiendas_nube", "cod"},
        {"historico_stock_nube", "ean"},
        {"codaux", "cod"}};
    for (const auto &par : tablasNube) {
      qN.prepare(QString("UPDATE %1 SET %2 = ? WHERE %2 = ?").arg(par.first, par.second));
      qN.addBindValue(newCod);
      qN.addBindValue(oldCod);
      qN.exec();
    }
  }

  qDebug() << "Cambio de codigo propagado con exito de" << oldCod << "a" << newCod;
  return true;
}

bool baseDatos::existeArticuloEnNube(QString cod) {
  // Intentar usar la conexión existente "NUBE" creada por SyncManager
  QSqlDatabase dbNube = QSqlDatabase::database("NUBE");
  if (!dbNube.isOpen()) {
    qDebug() << "Nube no conectada, no se puede verificar duplicidad remota.";
    return false;
  }

  QSqlQuery q(dbNube);
  q.prepare("SELECT cod FROM articulos WHERE cod = ?");
  q.addBindValue(cod);
  if (q.exec() && q.next()) {
    return true;
  }
  return false;
}

QSqlRecord baseDatos::getArticuloNube(QString cod) {
  QSqlDatabase dbNube = QSqlDatabase::database("NUBE");
  if (!dbNube.isOpen()) return QSqlRecord();

  QSqlQuery q(dbNube);
  q.prepare("SELECT * FROM articulos WHERE cod = ?");
  q.addBindValue(cod);
  if (q.exec() && q.next()) {
    return q.record();
  }
  return QSqlRecord();
}

bool baseDatos::actualizarArticuloDesdeRecord(QString cod, const QSqlRecord &record) {
  QSqlDatabase dbLocal = QSqlDatabase::database(conf->getConexionLocal());
  QSqlQuery q(dbLocal);

  // Campos a sincronizar desde la nube al local (ignorando stock)
  q.prepare("UPDATE articulos SET descripcion = ?, pvp = ?, iva = ?, familia = ?, "
            "fabricante = ?, precio_compra = ? WHERE cod = ?");

  q.addBindValue(record.value("descripcion"));
  q.addBindValue(record.value("pvp"));
  q.addBindValue(record.value("iva"));
  q.addBindValue(record.value("familia"));
  q.addBindValue(record.value("fabricante"));
  q.addBindValue(record.value("precio_compra"));
  q.addBindValue(cod);

  if (!q.exec()) {
    qDebug() << "Error actualizando articulo desde nube:" << q.lastError().text();
    return false;
  }
  return true;
}

QSqlQuery baseDatos::ventasClientes(QString nombreConexion, QDate fechaI,
                                    QDate fechaF) {
  QSqlDatabase db = QSqlDatabase::database(nombreConexion);
  QSqlQuery consulta(db);
  
  QString desde = fechaI.toString("yyyy-MM-01");
  QDate finMes(fechaF.year(), fechaF.month(), fechaF.daysInMonth());
  QString hasta = finMes.toString("yyyy-MM-dd");

  // Si existe la tabla histórica ticketss, unificamos con tickets
  if (db.tables().contains("ticketss")) {
      consulta.prepare("SELECT cliente, SUM(total) FROM ("
                       "  SELECT cliente, total FROM tickets WHERE fecha BETWEEN ? AND ? "
                       "  UNION ALL "
                       "  SELECT cliente, total FROM ticketss WHERE fecha BETWEEN ? AND ? "
                       ") AS todas_ventas WHERE cliente > 0 GROUP BY cliente");
      consulta.bindValue(0, desde);
      consulta.bindValue(1, hasta);
      consulta.bindValue(2, desde);
      consulta.bindValue(3, hasta);
  } else {
      consulta.prepare("SELECT cliente, SUM(total) FROM tickets "
                       "WHERE fecha BETWEEN ? AND ? AND cliente > 0 GROUP BY cliente");
      consulta.bindValue(0, desde);
      consulta.bindValue(1, hasta);
  }

  if (!consulta.exec()) {
      qDebug() << "Error en ventasClientes (" << nombreConexion << "):" << consulta.lastError().text();
  }
  
  return consulta;
}

double baseDatos::valeCliente(QString nombreConexion, QString idCLiente) {
  QSqlQuery consulta(QSqlDatabase::database(nombreConexion));
  // NOTA: numRowsAffected() no funciona con SELECT (siempre devuelve -1 o 0).
  // Se usa consulta.next() para comprobar si hay resultado.
  consulta.prepare("SELECT cantidad FROM vales WHERE idCLiente = ? "
                   "AND estado = 1 ORDER BY fechaEmision DESC, vale_uuid DESC LIMIT 1");
  consulta.bindValue(0, idCLiente);
  if (consulta.exec() && consulta.next()) {
    return consulta.value(0).toDouble();
  }
  return 0;
}

bool baseDatos::caducarVales(QString nombreConexion) {
  QSqlQuery consulta(QSqlDatabase::database(nombreConexion));
  // Marcar todos los vales activos como caducados (estado 1 → 0)
  // Solo se ejecuta en local; el SyncManager propaga el cambio a la nube
  if (consulta.exec("UPDATE vales SET estado = 0 WHERE estado = 1")) {
    qDebug() << "Vales caducados correctamente en" << nombreConexion
             << "(" << consulta.numRowsAffected() << "registros)";
    return true;
  }
  qDebug() << "Error al caducar vales:" << consulta.lastError();
  return false;
}

int baseDatos::idVale(QString nombreConexion, QString idCliente) {
  QSqlQuery consulta(QSqlDatabase::database(nombreConexion));
  // NOTA: numRowsAffected() no funciona con SELECT (siempre devuelve -1 o 0).
  // Se usa consulta.next() para comprobar si hay resultado.
  consulta.prepare("SELECT idVales FROM vales WHERE idCliente= ? "
                   "AND estado = 1 ORDER BY fechaEmision DESC, vale_uuid DESC LIMIT 1");
  consulta.bindValue(0, idCliente);
  if (consulta.exec() && consulta.next()) {
    return consulta.value(0).toInt();
  }
  return 0;
}

bool baseDatos::usarVale(QString nombreConexion, int idVale) {
  QSqlQuery consulta(QSqlDatabase::database(nombreConexion));
  consulta.prepare("UPDATE vales SET estado = 2, fechaUso = CURRENT_DATE() "
                   "WHERE idvales = ?");
  consulta.bindValue(0, idVale);
  if (consulta.exec()) {
    return true;
  }
  return false;
}

// NOTA: valesPendientesMarcar, hayValesPendientesMarcar, valesPendientes y
// borrarValePendiente han sido eliminados (2026-04-11).
// La propagación del estado de los vales se hace ahora vía nube
// (SyncManager):
//   - usarVale() marca en local + nube directamente
//   - Si la nube no está disponible, sync_cola propaga el cambio
//   automáticamente

QSqlQuery baseDatos::tickesPorCLiente(QString nombreConexion, QString fechaI,
                                      QString fechaF, QString idCliente) {
  QSqlQuery consulta(QSqlDatabase::database(nombreConexion));
  consulta.prepare("SELECT * FROM tickets WHERE cliente = ? "
                   "AND fecha BETWEEN ? AND ?");
  consulta.bindValue(0, idCliente);
  consulta.bindValue(1, fechaI);
  consulta.bindValue(2, fechaF);

  if (consulta.exec()) {
    qDebug() << consulta.lastQuery() << consulta.boundValue(0).toString()
             << consulta.boundValue(1).toString()
             << consulta.boundValue(2).toString();
    consulta.first();
    return consulta;
  }
  qDebug() << consulta.lastError();
  return consulta;
}

QSqlQuery baseDatos::productosPorClienteCantidad(QString nombreConexion,
                                                 QString idCliente,
                                                 QDate fechaI, QDate fechaF, bool consolidado) {
  QSqlDatabase db = QSqlDatabase::database(nombreConexion);
  QSqlQuery consulta(db);
  // Evitar caché intermedio de filas en el cliente para mejorar velocidad de lectura
  consulta.setForwardOnly(true);

  QString queryStr;
  if (consolidado) {
    // Unir tickets Serie A (nticket = CAST(t.ticket AS CHAR)) y Serie B (nticket = CONCAT('B', t.ticket))
    // usando CAST explícito para aprovechar los índices idx_cliente_fecha y nticket
    QString subQuery =
        "SELECT l.cod, l.descripcion, l.cantidad "
        "FROM tickets t "
        "INNER JOIN lineasticket l ON l.nticket = CAST(t.ticket AS CHAR) "
        "WHERE t.cliente = ? AND t.fecha BETWEEN ? AND ? "
        "UNION ALL "
        "SELECT l.cod, l.descripcion, l.cantidad "
        "FROM ticketss t "
        "INNER JOIN lineasticket l ON l.nticket = CONCAT('B', t.ticket) "
        "WHERE t.cliente = ? AND t.fecha BETWEEN ? AND ?";

    queryStr = "SELECT cod, descripcion, SUM(cantidad) AS total FROM (" + subQuery + ") AS sub "
               "GROUP BY cod, descripcion ORDER BY total DESC";
    consulta.prepare(queryStr);
    consulta.bindValue(0, idCliente);
    consulta.bindValue(1, fechaI.toString("yyyy-MM-dd"));
    consulta.bindValue(2, fechaF.toString("yyyy-MM-dd"));
    consulta.bindValue(3, idCliente);
    consulta.bindValue(4, fechaI.toString("yyyy-MM-dd"));
    consulta.bindValue(5, fechaF.toString("yyyy-MM-dd"));
  } else {
    // Filtrar primero en tickets por (cliente, fecha) y cruzar con lineasticket por índice nticket
    queryStr = "SELECT l.cod, l.descripcion, SUM(l.cantidad) AS total "
               "FROM tickets t "
               "INNER JOIN lineasticket l ON l.nticket = CAST(t.ticket AS CHAR) "
               "WHERE t.cliente = ? AND t.fecha BETWEEN ? AND ? "
               "GROUP BY l.cod, l.descripcion ORDER BY total DESC";
    consulta.prepare(queryStr);
    consulta.bindValue(0, idCliente);
    consulta.bindValue(1, fechaI.toString("yyyy-MM-dd"));
    consulta.bindValue(2, fechaF.toString("yyyy-MM-dd"));
  }

  if (!consulta.exec()) {
    qDebug() << consulta.lastError() << "en productosPorClienteCantidad";
  }
  return consulta;
}

QSqlQuery baseDatos::productosPorClienteFecha(QString nombreConexion,
                                              QString idCliente, QDate fechaI,
                                              QDate fechaF, bool consolidado) {
  QSqlDatabase db = QSqlDatabase::database(nombreConexion);
  QSqlQuery consulta(db);
  // Activar modo forwardOnly para minimizar consumo de memoria y acelerar la iteración
  consulta.setForwardOnly(true);

  QString queryStr;
  if (consolidado) {
    // Unir tickets Serie A y Serie B aprovechando el índice de nticket y limitando a 1000 registros
    QString subQuery =
        "SELECT l.cod, l.descripcion, l.cantidad, DATE_FORMAT(t.fecha, '%Y-%m-%d') AS fecha "
        "FROM tickets t "
        "INNER JOIN lineasticket l ON l.nticket = CAST(t.ticket AS CHAR) "
        "WHERE t.cliente = ? AND t.fecha BETWEEN ? AND ? "
        "UNION ALL "
        "SELECT l.cod, l.descripcion, l.cantidad, DATE_FORMAT(t.fecha, '%Y-%m-%d') AS fecha "
        "FROM ticketss t "
        "INNER JOIN lineasticket l ON l.nticket = CONCAT('B', t.ticket) "
        "WHERE t.cliente = ? AND t.fecha BETWEEN ? AND ?";

    queryStr = "SELECT cod, descripcion, cantidad, fecha FROM (" + subQuery + ") AS sub "
               "ORDER BY fecha DESC LIMIT 1000";
    consulta.prepare(queryStr);
    consulta.bindValue(0, idCliente);
    consulta.bindValue(1, fechaI.toString("yyyy-MM-dd"));
    consulta.bindValue(2, fechaF.toString("yyyy-MM-dd"));
    consulta.bindValue(3, idCliente);
    consulta.bindValue(4, fechaI.toString("yyyy-MM-dd"));
    consulta.bindValue(5, fechaF.toString("yyyy-MM-dd"));
  } else {
    // Filtrar por cliente y fecha en tickets usando índice y limitar a 1000 líneas recientes
    queryStr = "SELECT l.cod, l.descripcion, l.cantidad, DATE_FORMAT(t.fecha, '%Y-%m-%d') AS fecha "
               "FROM tickets t "
               "INNER JOIN lineasticket l ON l.nticket = CAST(t.ticket AS CHAR) "
               "WHERE t.cliente = ? AND t.fecha BETWEEN ? AND ? "
               "ORDER BY t.fecha DESC LIMIT 1000";
    consulta.prepare(queryStr);
    consulta.bindValue(0, idCliente);
    consulta.bindValue(1, fechaI.toString("yyyy-MM-dd"));
    consulta.bindValue(2, fechaF.toString("yyyy-MM-dd"));
  }

  if (!consulta.exec()) {
    qDebug() << consulta.lastError() << "en productosPorClienteFecha";
  }
  return consulta;
}

QString baseDatos::nombreFamilia(QString id) {
  QSqlQuery consulta(QSqlDatabase::database(conf->getConexionLocal()));
  consulta.prepare("SELECT * FROM familias WHERE id LIKE ?");
  consulta.bindValue(0, id);
  consulta.exec();
  if (consulta.first() == true) {
    return consulta.value(1).toString();
  }
  return "Sin familia asignada";
}

QString baseDatos::nombreFabricante(QString id) {
  QSqlQuery consulta(QSqlDatabase::database(conf->getConexionLocal()));
  consulta.prepare("SELECT * FROM fabricantes WHERE id LIKE ?");
  consulta.bindValue(0, id);
  consulta.exec();
  if (consulta.first() == true) {
    return consulta.value(1).toString();
  }
  return "Sin asignar";
}

QString baseDatos::nombreUsusario(QString id, QString base) {
  QSqlQuery consulta(QSqlDatabase::database(base));
  consulta.prepare("SELECT * FROM usuarios WHERE id LIKE ?");
  consulta.bindValue(0, id);
  consulta.exec();
  if (consulta.first() == true) {
    return consulta.value(1).toString();
  }
  return "Sin asignar";
}

QString baseDatos::nombreCliente(QString id) {
  QSqlQuery consulta(QSqlDatabase::database(conf->getConexionLocal()));
  consulta.prepare("SELECT nombre, apellidos FROM clientes WHERE idCliente = ?");
  consulta.bindValue(0, id.trimmed().toInt());
  if (consulta.exec() && consulta.first()) {
    const QString nombre = consulta.value("nombre").toString().trimmed();
    const QString apellidos = consulta.value("apellidos").toString().trimmed();
    const QString completo = (nombre + QLatin1Char(' ') + apellidos).trimmed();
    return completo.isEmpty() ? QStringLiteral("Sin asignar") : completo;
  }
  return "Sin asignar";
}

QString baseDatos::etiquetaCliente(QString idCliente) {
  QSqlQuery consulta(QSqlDatabase::database(conf->getConexionLocal()));
  consulta.prepare("SELECT nombre, apellidos, direccion, cp, localidad, "
                   "provincia, nif, pais FROM clientes WHERE idCliente = ?");
  consulta.bindValue(0, idCliente.trimmed().toInt());
  if (consulta.exec() && consulta.first()) {
    const QString nombreCompleto =
        (consulta.value("nombre").toString().trimmed() + QLatin1Char(' ') +
         consulta.value("apellidos").toString().trimmed())
            .trimmed();
    const QString direccion = consulta.value("direccion").toString().trimmed();
    const QString cp = consulta.value("cp").toString().trimmed();
    const QString localidad = consulta.value("localidad").toString().trimmed();
    const QString provincia = consulta.value("provincia").toString().trimmed();
    const QString nif = consulta.value("nif").toString().trimmed();
    const QString pais = consulta.value("pais").toString().trimmed().toUpper();

    QString cliente;
    cliente += nombreCompleto.toHtmlEscaped() + "<br>";
    cliente += direccion.toHtmlEscaped() + "<br>";
    cliente += cp.toHtmlEscaped() + "  " + localidad.toHtmlEscaped() + "<br>";
    QString lineaProv = provincia.toHtmlEscaped();
    if (!pais.isEmpty() && pais != QLatin1String("ES")) {
      lineaProv += (lineaProv.isEmpty() ? QString() : QStringLiteral(" (")) +
                   pais.toHtmlEscaped() +
                   (lineaProv.isEmpty() ? QString() : QStringLiteral(")"));
    }
    cliente += lineaProv + "<br>";
    cliente += "N.I.F: " + nif.toHtmlEscaped();
    return cliente;
  }
  return "Sin asignar";
}

QString baseDatos::nombreFormaPago(QString id, QString base) {
  QSqlQuery consulta(QSqlDatabase::database(base));
  
  // 1. Intentar buscar por ID (numérico)
  consulta.prepare("SELECT tipo FROM fpago WHERE id = ?");
  consulta.bindValue(0, id.toInt());
  if (consulta.exec() && consulta.first()) {
    return consulta.value(0).toString();
  }
  
  // 2. Fallback: Si no es un número o no se encontró, intentar buscar por el nombre directamente
  // (útil si hay registros antiguos que guardaron el texto en lugar del ID)
  consulta.prepare("SELECT tipo FROM fpago WHERE tipo LIKE ?");
  consulta.bindValue(0, id);
  if (consulta.exec() && consulta.first()) {
    return consulta.value(0).toString();
  }

  return "Sin forma de pago asignada";
}

QString baseDatos::idFormaPago(QString fpago, QString base) {
  QSqlQuery consulta(QSqlDatabase::database(base));
  consulta.prepare("SELECT id FROM fpago WHERE tipo LIKE ?");
  consulta.bindValue(0, fpago);
  if (consulta.exec() == true) {
    consulta.first();
    return consulta.value(0).toString();
  }
  return nullptr;
}

/**
 * @brief Comprueba si una forma de pago dada (por ID o por nombre) corresponde a efectivo (contado).
 * @param fpago Nombre o ID de la forma de pago
 * @param base Nombre de la conexión a la base de datos
 * @return true si es forma de pago en efectivo (campo 'efectivo' == 1), false en caso contrario
 */
bool baseDatos::esFormaPagoEfectivo(QString fpago, QString base) {
  if (fpago.isEmpty()) {
    return true; // Si no se indica forma de pago, asumimos efectivo por defecto
  }

  QSqlQuery consulta(QSqlDatabase::database(base));
  consulta.prepare("SELECT efectivo FROM fpago WHERE tipo = ? OR id = ?");
  consulta.bindValue(0, fpago);
  consulta.bindValue(1, fpago);
  if (consulta.exec() && consulta.first()) {
    return (consulta.value(0).toInt() == 1);
  }

  // Comprobación de respaldo por texto si la consulta no devuelve datos
  QString fpLower = fpago.toLower();
  if (fpLower.contains("efectivo") || fpLower.contains("contado")) {
    return true;
  }
  return false;
}

bool baseDatos::insertarEtiqueta(QString base, QString etiqueta) {
  QSqlQuery consulta(QSqlDatabase::database(base));
  consulta.prepare("INSERT INTO etiquetas (cod) VALUES (?)");
  consulta.bindValue(0, etiqueta);
  if (consulta.exec() == true) {
    qDebug() << "Codigo insertado con exito";
    return true;
  }
  qDebug() << consulta.lastError();
  return false;
}

bool baseDatos::modificarTienda(QStringList datos) {
  QSqlQuery consulta(QSqlDatabase::database(conf->getConexionLocal()));
  consulta.prepare(
      "UPDATE tiendas SET nombre = ? , direccion = ? , ciudad = ? , telefono = "
      "? , whatsapp = ? "
      ", email = ? , ip = ? , usuario = ? , password = ? , master = ? , local "
      "= ?, baseDatos = ?, puerto = ?, ssl_ca = ? WHERE id = ?");
  consulta.bindValue(0, datos.at(1));
  consulta.bindValue(1, datos.at(2));
  consulta.bindValue(2, datos.at(3));
  consulta.bindValue(3, datos.at(4));
  consulta.bindValue(4, datos.at(5));
  consulta.bindValue(5, datos.at(6));
  consulta.bindValue(6, datos.at(7));
  consulta.bindValue(7, datos.at(8));
  consulta.bindValue(8, datos.at(9));
  consulta.bindValue(9, datos.at(10));
  consulta.bindValue(10, datos.at(11));
  consulta.bindValue(11, datos.at(12));
  consulta.bindValue(12, datos.at(13).toInt());
  consulta.bindValue(13, datos.at(14)); // ssl_ca
  consulta.bindValue(14, datos.at(0));  // id
  if (consulta.exec()) {
    // Si se marcó como local (índice 11), asegurar que ninguna otra tienda quede como local
    if (datos.at(11) == "1") {
      QSqlQuery qReset(QSqlDatabase::database(conf->getConexionLocal()));
      qReset.prepare("UPDATE tiendas SET local = 0 WHERE id != ?");
      qReset.bindValue(0, datos.at(0));
      qReset.exec();
    }
    // Si se marcó como master (índice 10), asegurar que ninguna otra tienda quede como master
    if (datos.at(10) == "1") {
      QSqlQuery qResetM(QSqlDatabase::database(conf->getConexionLocal()));
      qResetM.prepare("UPDATE tiendas SET master = 0 WHERE id != ?");
      qResetM.bindValue(0, datos.at(0));
      qResetM.exec();
    }
    return true;
  }
  m_lastError = consulta.lastError().text();
  return false;
}

bool baseDatos::borrarTienda(QString dato) {
  QSqlQuery consulta(QSqlDatabase::database(conf->getConexionLocal()));
  consulta.prepare("DELETE FROM tiendas where id = ?");
  consulta.bindValue(0, dato);
  if (consulta.exec()) {
    return true;
  }
  return false;
}

bool baseDatos::crearTienda(QStringList datos) {
  QSqlQuery consulta(QSqlDatabase::database(conf->getConexionLocal()));
  consulta.prepare("INSERT INTO tiendas (nombre, direccion, ciudad, telefono, "
                   "whatsapp, email, ip, "
                   "usuario, password, master, local, baseDatos, puerto, "
                   "ssl_ca) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)");

  // Vincular todos los parámetros necesarios para la consulta SQL
  consulta.bindValue(0, datos.at(1));
  consulta.bindValue(1, datos.at(2));
  consulta.bindValue(2, datos.at(3));
  consulta.bindValue(3, datos.at(4));
  consulta.bindValue(4, datos.at(5));
  consulta.bindValue(5, datos.at(6));
  consulta.bindValue(6, datos.at(7));
  consulta.bindValue(7, datos.at(8));
  consulta.bindValue(8, datos.at(9));
  consulta.bindValue(9, datos.at(10));
  consulta.bindValue(10, datos.at(11));
  consulta.bindValue(11, datos.at(12));
  consulta.bindValue(12, datos.at(13).toInt());
  consulta.bindValue(13, datos.at(14));

  // Comprobar duplicados por nombre o IP
  QSqlQuery check(QSqlDatabase::database(conf->getConexionLocal()));
  check.prepare("SELECT id FROM tiendas WHERE nombre = ? OR ip = ?");
  check.bindValue(0, datos.at(1));
  check.bindValue(1, datos.at(7));
  if (check.exec() && check.next()) {
      m_lastError = "Ya existe una tienda con ese nombre o IP.";
      return false;
  }

  if (consulta.exec()) {
    return true;
  }
  m_lastError = consulta.lastError().text();
  qDebug() << "Error en crearTienda:" << m_lastError;
  return false;
}

QSqlQuery baseDatos::tiendas(QSqlDatabase db) {
  // Devuelve las tiendas remotas (excluye la marcada como local y las IP de
  // loopback)
  QSqlQuery consulta(db);
  if (!consulta.exec("SELECT * FROM tiendas WHERE local = 0 ")) {
    qDebug() << consulta.lastError();
  }
  return consulta;
}

int baseDatos::idTiendaDesdeNombre(QSqlDatabase db, QString nombreTienda) {
  QSqlQuery consulta(db);
  consulta.prepare("SELECT id FROM tiendas WHERE nombre = ?");
  consulta.bindValue(0, nombreTienda);
  if (!consulta.exec()) {
    qDebug() << consulta.lastError();
  }
  consulta.first();
  return consulta.value(0).toInt();
}

QString baseDatos::nombreProveedor(QString id, QString base) {
  QSqlQuery consulta(QSqlDatabase::database(base));
  consulta.prepare("SELECT nombre FROM proveedores WHERE idProveedor LIKE ?");
  consulta.bindValue(0, id);
  if (consulta.exec() == true) {
    consulta.first();
    return consulta.value(0).toString();
  }
  return 0;
}

QString baseDatos::idProveedor(QString nombre, QString base) {
  QSqlQuery consulta(QSqlDatabase::database(base));
  // Limpieza de espacios para mayor robustez
  consulta.prepare("SELECT idProveedor FROM proveedores WHERE TRIM(nombre) = "
                   "TRIM(?) LIMIT 1");
  consulta.bindValue(0, nombre);
  if (consulta.exec() && consulta.first()) {
    return consulta.value(0).toString();
  }
  return QString();
}

bool baseDatos::modificarProveedor(QSqlDatabase db, QStringList datos,
                                   QString dato) {
  QSqlQuery consulta(db);
  qDebug() << datos;
  consulta.prepare(
      "UPDATE proveedores SET nombre = ?, nif = ? , direccion = ?, cp = ?, "
      "localidad= ?, "
      "provincia = ?, representante = ?, telefonor = ?, mailr = ?, telefono = "
      "?, mail = ?, "
      "descuento = ?, formapago = ?, notas = ? WHERE idProveedor = ?");
  // consulta.bindValue(0,datos.at(0).toInt());
  consulta.bindValue(0, datos.at(1));
  consulta.bindValue(1, datos.at(2));
  consulta.bindValue(2, datos.at(3));
  consulta.bindValue(3, datos.at(4));
  consulta.bindValue(4, datos.at(5));
  consulta.bindValue(5, datos.at(6));
  consulta.bindValue(6, datos.at(7));
  consulta.bindValue(7, datos.at(8));
  consulta.bindValue(8, datos.at(9));
  consulta.bindValue(9, datos.at(10));
  consulta.bindValue(10, datos.at(11));
  consulta.bindValue(11, datos.at(12).toDouble());
  consulta.bindValue(12, datos.at(14).toInt());
  consulta.bindValue(13, datos.at(15));
  consulta.bindValue(14, dato.toInt());
  if (!consulta.exec()) {
    QMessageBox msgBox;
    msgBox.setText("Error base de datos");
    msgBox.setInformativeText(consulta.lastError().text());
    msgBox.exec();
    qDebug() << consulta.lastError();
    return false;
  } else {
    qDebug() << "Articulo insertado";
    return true;
  }
}

bool baseDatos::borrarProveedor(QSqlDatabase db, QString dato) {
  QSqlQuery consulta(db);
  consulta.prepare("DELETE FROM proveedores WHERE idProveedor LIKE ?");
  consulta.bindValue(0, dato);
  if (!consulta.exec()) {
    qDebug() << consulta.lastError();

    return false;
  } else {
    db.commit();
    return true;
  }
}

QString baseDatos::descuentoProveedor(QString proveedor) {
  QSqlQuery consulta(QSqlDatabase::database(conf->getConexionLocal()));
  consulta.prepare("SELECT descuento FROM proveedores WHERE nombre LIKE ?");
  consulta.bindValue(0, proveedor);
  if (consulta.exec() && consulta.first()) {
    return consulta.value(0).toString();
  }
  return QString();
}

QStringList baseDatos::listadoProveedores(QString db) {
  QStringList proveedores;
  QSqlQuery consulta(QSqlDatabase::database(db));
  consulta.exec("SELECT nombre FROM proveedores ORDER BY nombre ASC");
  while (consulta.next()) {
    proveedores << consulta.value("nombre").toString();
  }
  return proveedores;
}

QString baseDatos::codigoParaNuevoProveedor() {
  QSqlQuery consulta(QSqlDatabase::database(conf->getConexionLocal()));
  int id = 1;
  if (consulta.exec("SELECT max(idProveedor) FROM proveedores") && consulta.first()) {
    id = consulta.value(0).toInt() + 1;
  }
  return QString::number(id);
}

QString baseDatos::codigoDesdeAux(QString base, QString aux) {
  // Normalizar espacios antes de buscar en codaux para evitar falsos negativos del lector
  const QString auxLimpio = aux.trimmed();
  if (auxLimpio.isEmpty()) {
    return QString();
  }
  QSqlQuery consulta(QSqlDatabase::database(base));
  consulta.prepare("SELECT cod FROM codaux WHERE aux = ? LIMIT 1");
  consulta.bindValue(0, auxLimpio);
  if (consulta.exec() && consulta.first()) {
    return consulta.value(0).toString().trimmed();
  }
  return QString();
}

QSqlQuery baseDatos::datosTicket(QString base, QString nTicket, bool esSerieB) {
  QSqlQuery consulta(QSqlDatabase::database(base));
  const QString tabla = esSerieB ? QStringLiteral("ticketss") : QStringLiteral("tickets");
  consulta.prepare(QString("SELECT * FROM %1 WHERE ticket = ?").arg(tabla));
  consulta.bindValue(0, nTicket);
  consulta.exec();
  consulta.first();
  return consulta;
}

QSqlQuery baseDatos::consultarLineasTicket(QString base, QString nTicket, bool esSerieB) {
  QSqlQuery consulta(QSqlDatabase::database(base));
  const QString clave = (esSerieB && !nTicket.startsWith(QLatin1Char('B')))
                            ? QStringLiteral("B") + nTicket
                            : nTicket;
  consulta.prepare("SELECT * FROM lineasticket WHERE nticket = ?");
  consulta.bindValue(0, clave);
  consulta.exec();
  return consulta;
}

double baseDatos::obtenerNumeroUltimoTicket(QSqlDatabase db) {
  QSqlQuery consulta(db);
  if (consulta.exec("SELECT max(ticket) FROM tickets") && consulta.first()) {
    return consulta.value(0).toDouble();
  }
  return 0.0;
}

/**
 * @brief Obtiene el siguiente número de ticket de forma atómica.
 *
 * Utiliza FOR UPDATE para bloquear la lectura del máximo ticket,
 * garantizando que dos puestos no obtengan el mismo número.
 * Consulta tanto la tabla 'tickets' como 'ticketss' para evitar colisiones.
 *
 * @warning DEBE llamarse dentro de una transacción activa (db.transaction()).
 * @param db Conexión a la base de datos (debe tener una transacción abierta).
 * @return El siguiente número de ticket disponible.
 */
int baseDatos::obtenerSiguienteTicketAtomico(QSqlDatabase db) {
  QSqlQuery consulta(db);
  // Obtenemos el máximo de ambas tablas con bloqueo FOR UPDATE
  // para que otro puesto que intente lo mismo espere a que esta
  // transacción termine (commit/rollback).
  bool ok = consulta.exec(
      "SELECT GREATEST("
      "  COALESCE((SELECT MAX(ticket) FROM tickets FOR UPDATE), 0),"
      "  COALESCE((SELECT MAX(ticket) FROM ticketss FOR UPDATE), 0)"
      ") + 1 AS siguiente");
  if (ok && consulta.first()) {
    return consulta.value(0).toInt();
  }
  // Fallback: si falla la consulta atómica, usar el método clásico
  qWarning() << "obtenerSiguienteTicketAtomico: fallback al método no-atómico"
             << consulta.lastError().text();
  return static_cast<int>(obtenerNumeroUltimoTicket(db)) + 1;
}

QSqlQuery baseDatos::tcketsPendientes(QSqlDatabase db) {
  QSqlQuery consulta(db);
  consulta.exec("SELECT * FROM ticket_tmp");
  // consulta.first();

  return consulta;
}

int baseDatos::maxTicketPendiente(QSqlDatabase db) {
  QSqlQuery consulta(db);

  if (consulta.exec("SELECT max(orden) FROM ticket_tmp")) {
    if (consulta.first() && !consulta.value(0).isNull()) {
      return consulta.value(0).toInt();
    }
  }
  return 0;
}

bool baseDatos::nuevoTicketTmp(int orden, int cliente, int vendedor) {
  QSqlQuery consulta(QSqlDatabase::database(conf->getConexionLocal()));
  consulta.prepare("INSERT INTO ticket_tmp VALUES (?,?,?)");
  consulta.bindValue(0, orden);
  consulta.bindValue(1, cliente);
  consulta.bindValue(2, vendedor);
  if (!consulta.exec()) {
    qDebug() << consulta.lastError().text();
    return false;
  } else {
    return true;
  }
}

bool baseDatos::actualizarClienteTicketTmp(int orden, int cliente) {
  if (orden <= 0 || cliente <= 0)
    return false;
  QSqlQuery consulta(QSqlDatabase::database(conf->getConexionLocal()));
  consulta.prepare("UPDATE ticket_tmp SET cliente = ? WHERE orden = ?");
  consulta.bindValue(0, cliente);
  consulta.bindValue(1, orden);
  if (!consulta.exec()) {
    qDebug() << consulta.lastError().text();
    return false;
  }
  return true;
}

bool baseDatos::grabarTicket(QString base, QString serie, QStringList datos) {
  if (!esTablaTicketsValida(serie)) {
    qWarning() << "grabarTicket: tabla de tickets no permitida:" << serie;
    return false;
  }
  QSqlQuery consulta(QSqlDatabase::database(base));
  consulta.prepare("INSERT INTO `" + serie +
                   "` VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?)");
  // consulta.bindValue(0,serie);
  for (int i = 0; i < datos.length(); ++i) {
    consulta.bindValue(i, datos.at(i));
  }
  if (consulta.exec()) {
    return true;
  }
  qDebug() << consulta.lastError().text();
  return false;
}

bool baseDatos::grabarLineaTicket(QStringList datos) {
  QSqlQuery consulta(QSqlDatabase::database(conf->getConexionLocal()));
  consulta.prepare(
      "INSERT INTO lineasticket VALUES (NULL,?,?,?,?,?,?,?,?,?,?)");
  for (int i = 0; i < datos.length(); ++i) {
    consulta.bindValue(i, datos.at(i));
  }
  if (consulta.exec()) {
    return true;
  }
  qDebug() << consulta.lastError().text() << "en grabarlineaticket";
  return false;
}

bool baseDatos::borrarTicketTmp(int ticket) {
  QSqlQuery consulta(QSqlDatabase::database(conf->getConexionLocal()));
  consulta.prepare("DELETE FROM ticket_tmp WHERE orden = ?");
  consulta.bindValue(0, ticket);
  if (consulta.exec()) {
    return true;
  }
  qDebug() << consulta.lastError().text();
  return false;
}

bool baseDatos::modificarCliente(QSqlDatabase db, QStringList datos,
                                 QString dato,
                                 const DatosOnlineCliente *datosOnline) {
  QSqlQuery consulta(db);
  if (datosOnline) {
    const QString paisNorm = datosOnline->pais.trimmed().toUpper().left(2);
    consulta.prepare(
        "UPDATE clientes SET idCliente = ? , nombre = ? , apellidos = ? , "
        "direccion = ? , cp = ? , "
        "localidad = ? , provincia = ? , nif = ? , telefono = ? , telefono2 = ? , "
        "mail = ? , descuento = ? , fechaAlta = ? , notas = ? , "
        "pais = ? , origen_web = ? , envio_nombre = ? , envio_direccion = ? , "
        "envio_cp = ? , envio_localidad = ? , envio_provincia = ? , "
        "envio_pais = ? , envio_telefono = ? , wc_customer_id = ? "
        "WHERE idCliente = ?");
    consulta.bindValue(0, datos.at(0).toInt());
    consulta.bindValue(1, datos.at(1));
    consulta.bindValue(2, datos.at(2));
    consulta.bindValue(3, datos.at(3));
    consulta.bindValue(4, datos.at(4));
    consulta.bindValue(5, datos.at(5));
    consulta.bindValue(6, datos.at(6));
    consulta.bindValue(7, datos.at(7));
    consulta.bindValue(8, datos.at(8));
    consulta.bindValue(9, datos.at(9));
    consulta.bindValue(10, datos.at(10));
    consulta.bindValue(11, datos.at(11).toFloat());
    consulta.bindValue(12, datos.at(12));
    consulta.bindValue(13, datos.at(13));
    consulta.bindValue(14, paisNorm.isEmpty() ? QStringLiteral("ES") : paisNorm);
    consulta.bindValue(15, datosOnline->origenWeb ? 1 : 0);
    consulta.bindValue(16, textoOpcionalNullable(datosOnline->envioNombre, 100));
    consulta.bindValue(17, textoOpcionalNullable(datosOnline->envioDireccion, 150));
    consulta.bindValue(18, textoOpcionalNullable(datosOnline->envioCp, 10));
    consulta.bindValue(19, textoOpcionalNullable(datosOnline->envioLocalidad, 60));
    consulta.bindValue(20, textoOpcionalNullable(datosOnline->envioProvincia, 60));
    consulta.bindValue(21, textoOpcionalNullable(datosOnline->envioPais.toUpper(), 2));
    consulta.bindValue(22, textoOpcionalNullable(datosOnline->envioTelefono, 25));
    consulta.bindValue(23, datosOnline->wcCustomerId > 0
                               ? QVariant(datosOnline->wcCustomerId)
                               : QVariant(QMetaType(QMetaType::Int)));
    consulta.bindValue(24, dato.toInt());
  } else {
    consulta.prepare(
        "UPDATE clientes SET idCliente = ? , nombre = ? , apellidos = ? , "
        "direccion = ? , cp = ? , "
        "localidad = ? , provincia = ? , nif = ? , telefono = ? , telefono2 = ? "
        ", mail = ? , "
        "descuento = ? , fechaAlta = ? , notas = ? WHERE idCliente = ?");
    consulta.bindValue(0, datos.at(0).toInt());
    consulta.bindValue(1, datos.at(1));
    consulta.bindValue(2, datos.at(2));
    consulta.bindValue(3, datos.at(3));
    consulta.bindValue(4, datos.at(4));
    consulta.bindValue(5, datos.at(5));
    consulta.bindValue(6, datos.at(6));
    consulta.bindValue(7, datos.at(7));
    consulta.bindValue(8, datos.at(8));
    consulta.bindValue(9, datos.at(9));
    consulta.bindValue(10, datos.at(10));
    consulta.bindValue(11, datos.at(11).toFloat());
    consulta.bindValue(12, datos.at(12));
    consulta.bindValue(13, datos.at(13));
    consulta.bindValue(14, dato.toInt());
  }
  qDebug() << "Modificando cliente ID:" << dato;
  if (!consulta.exec()) {
    qWarning() << "Error modificando cliente:" << consulta.lastError().text();
    return false;
  } else {
    return true;
  }
}

bool baseDatos::borrarCliente(QSqlDatabase db, int idCliente) {
  QSqlQuery consulta(db);
  consulta.prepare("DELETE FROM clientes WHERE idCliente = ?");
  consulta.bindValue(0, idCliente);
  if (!consulta.exec()) {
    return false;
  } else {
    return true;
  }
}

bool baseDatos::crearCliente(QSqlDatabase db, QStringList datos,
                             const DatosOnlineCliente *datosOnline) {
  QSqlQuery consulta(db);
  if (datosOnline) {
    const QString paisNorm = datosOnline->pais.trimmed().toUpper().left(2);
    consulta.prepare(
        "INSERT INTO clientes (idCliente, nombre, apellidos, direccion, cp, "
        "localidad, provincia, nif, telefono, telefono2, mail, descuento, "
        "fechaAlta, notas, pais, origen_web, envio_nombre, envio_direccion, "
        "envio_cp, envio_localidad, envio_provincia, envio_pais, envio_telefono, "
        "wc_customer_id) VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)");
    consulta.bindValue(0, datos.at(0).toInt());
    consulta.bindValue(1, datos.at(1));
    consulta.bindValue(2, datos.at(2));
    consulta.bindValue(3, datos.at(3));
    consulta.bindValue(4, datos.at(4));
    consulta.bindValue(5, datos.at(5));
    consulta.bindValue(6, datos.at(6));
    consulta.bindValue(7, datos.at(7));
    consulta.bindValue(8, datos.at(8));
    consulta.bindValue(9, datos.at(9));
    consulta.bindValue(10, datos.at(10));
    consulta.bindValue(11, datos.at(11).toFloat());
    consulta.bindValue(12, datos.at(12));
    consulta.bindValue(13, datos.at(13));
    consulta.bindValue(14, paisNorm.isEmpty() ? QStringLiteral("ES") : paisNorm);
    consulta.bindValue(15, datosOnline->origenWeb ? 1 : 0);
    consulta.bindValue(16, textoOpcionalNullable(datosOnline->envioNombre, 100));
    consulta.bindValue(17, textoOpcionalNullable(datosOnline->envioDireccion, 150));
    consulta.bindValue(18, textoOpcionalNullable(datosOnline->envioCp, 10));
    consulta.bindValue(19, textoOpcionalNullable(datosOnline->envioLocalidad, 60));
    consulta.bindValue(20, textoOpcionalNullable(datosOnline->envioProvincia, 60));
    consulta.bindValue(21, textoOpcionalNullable(datosOnline->envioPais.toUpper(), 2));
    consulta.bindValue(22, textoOpcionalNullable(datosOnline->envioTelefono, 25));
    consulta.bindValue(23, datosOnline->wcCustomerId > 0
                               ? QVariant(datosOnline->wcCustomerId)
                               : QVariant(QMetaType(QMetaType::Int)));
  } else {
    consulta.prepare(
        "INSERT INTO clientes (idCliente, nombre, apellidos, direccion, cp, "
        "localidad, provincia, nif, telefono, telefono2, mail, descuento, "
        "fechaAlta, notas) VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?)");
    consulta.bindValue(0, datos.at(0).toInt());
    consulta.bindValue(1, datos.at(1));
    consulta.bindValue(2, datos.at(2));
    consulta.bindValue(3, datos.at(3));
    consulta.bindValue(4, datos.at(4));
    consulta.bindValue(5, datos.at(5));
    consulta.bindValue(6, datos.at(6));
    consulta.bindValue(7, datos.at(7));
    consulta.bindValue(8, datos.at(8));
    consulta.bindValue(9, datos.at(9));
    consulta.bindValue(10, datos.at(10));
    consulta.bindValue(11, datos.at(11).toFloat());
    consulta.bindValue(12, datos.at(12));
    consulta.bindValue(13, datos.at(13));
  }
  if (!consulta.exec()) {
    db.rollback();
    qDebug() << consulta.lastError();
    return false;
  } else {
    db.commit();
    qDebug() << consulta.executedQuery();

    qDebug() << "Cliente insertado";
    return true;
  }
}

double baseDatos::descuentoCliente(QString idCliente) {
  QSqlQuery consulta(QSqlDatabase::database(conf->getConexionLocal()));
  
  consulta.prepare("SELECT descuento FROM clientes WHERE idCliente = :idcliente");
  consulta.bindValue(":idcliente", idCliente);
  
  if (consulta.exec() && consulta.first()) {
    return consulta.value("descuento").toDouble();
  }
  return 0;
}

bool baseDatos::existeDatoEnTabla(QSqlDatabase db, QString tabla,
                                   QString columna, QString dato) {
  if (!esIdentificadorSqlValido(tabla) || !esIdentificadorSqlValido(columna)) {
    qWarning() << "existeDatoEnTabla: identificador no válido:" << tabla
               << columna;
    return false;
  }
  QSqlQuery consulta(db);

  consulta.prepare("SELECT * FROM `" + tabla + "` WHERE `" + columna +
                   "` = :dato");
  consulta.bindValue(":dato", dato);

  return consulta.exec() && consulta.next();
}

void baseDatos::insertarEnTabla(QSqlDatabase db, QString tabla,
                                QStringList datos) {
  if (datos.isEmpty()) {
    return;
  }
  if (!esIdentificadorSqlValido(tabla)) {
    qWarning() << "insertarEnTabla: tabla no válida:" << tabla;
    return;
  }
  QSqlQuery consulta(db);
  QString cadenaDatos;
  for (int i = 0; i < datos.length() - 1; ++i) {
    cadenaDatos += "?,";
  }
  cadenaDatos += "?";
  consulta.prepare("INSERT INTO `" + tabla + "` VALUES(NULL," + cadenaDatos +
                   ")");
  for (int i = 0; i < datos.length(); ++i) {
    consulta.bindValue(i, datos.at(i));
  }
  if (consulta.exec()) {
    return;
  }
  qDebug() << consulta.lastError();
}

void baseDatos::vaciarTabla(QString tabla, QSqlDatabase db) {
  if (!esIdentificadorSqlValido(tabla)) {
    qWarning() << "vaciarTabla: tabla no válida:" << tabla;
    return;
  }
  QSqlQuery consulta(db);
  consulta.exec("TRUNCATE `" + tabla + "`");
}

bool baseDatos::crearProveedor(QSqlDatabase db, QStringList datos) {
  QSqlQuery consulta(db);
  consulta.prepare(
      "INSERT INTO proveedores (idProveedor, nombre, nif, direccion, cp, "
      "localidad, provincia, representante, telefonoR, mailR, telefono, mail, "
      "descuento, fechaUltimaCompra, formaPago, notas) "
      "VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)");
  consulta.bindValue(0, datos.at(0).toInt());
  consulta.bindValue(1, datos.at(1));
  consulta.bindValue(2, datos.at(2));
  consulta.bindValue(3, datos.at(3));
  consulta.bindValue(4, datos.at(4));
  consulta.bindValue(5, datos.at(5));
  consulta.bindValue(6, datos.at(6));
  consulta.bindValue(7, datos.at(7));
  consulta.bindValue(8, datos.at(8));
  consulta.bindValue(9, datos.at(9));
  consulta.bindValue(10, datos.at(10));
  consulta.bindValue(11, datos.at(11));
  consulta.bindValue(12, datos.at(12).toFloat());
  consulta.bindValue(13, datos.at(13));
  consulta.bindValue(14, datos.at(14).toInt());
  consulta.bindValue(15, datos.at(15));
  if (!consulta.exec()) {
    QMessageBox msgBox;
    msgBox.setText("Error base de datos");
    msgBox.setInformativeText(consulta.lastError().text());
    msgBox.exec();
    qDebug() << consulta.lastError();
    return false;
  } else {
    qDebug() << "Articulo insertado";
    return true;
  }
}

double baseDatos::sumarColumna(QString base, QString tabla, QString campo,
                               QString campoCondicion, QString condicion) {
  if (campoCondicion.isNull())
    campoCondicion = campo;
  if (!esIdentificadorSqlValido(campo) || !esIdentificadorSqlValido(tabla) ||
      !esIdentificadorSqlValido(campoCondicion)) {
    qWarning() << "sumarColumna: identificador no válido:" << campo << tabla
               << campoCondicion;
    return 0.0;
  }
  QSqlQuery consulta(QSqlDatabase::database(base));
  consulta.prepare("SELECT sum(`" + campo + "`) FROM `" + tabla + "` WHERE `" +
                   campoCondicion + "` = ?");
  consulta.bindValue(0, condicion);
  if (!consulta.exec()) {
    qDebug() << "sumarColumna:" << consulta.lastError().text();
    return 0.0;
  }
  if (consulta.first()) {
    return consulta.value(0).toDouble();
  }
  return 0.0;
  return consulta.value(0).toDouble();
}

int baseDatos::contarLineas(QString tabla, QString base, QString campoCondicion,
                            QString condicion) {
  if (!esIdentificadorSqlValido(tabla) ||
      !esIdentificadorSqlValido(campoCondicion)) {
    qWarning() << "contarLineas: identificador no válido:" << tabla
               << campoCondicion;
    return 0;
  }
  // Se realiza una consulta SELECT COUNT(*) para contar las filas reales asociadas a la condición
  QSqlQuery consulta(QSqlDatabase::database(base));
  consulta.prepare("SELECT COUNT(*) FROM `" + tabla + "` WHERE `" +
                   campoCondicion + "` = ?");
  consulta.bindValue(0, condicion);
  if (consulta.exec() && consulta.first()) {
    return consulta.value(0).toInt();
  }
  return 0;
}

bool baseDatos::insertarES(QStringList datos, QString base, QString usuario) {
  QSqlQuery consulta(QSqlDatabase::database(base));
  // Se añade un parámetro más para el campo 'usuario'
  consulta.prepare("INSERT INTO entradasSalidas VALUES (NULL,?,?,?,?,?,?)");
  consulta.bindValue(0, datos.at(0)); // fecha
  consulta.bindValue(1, datos.at(1)); // hora
  consulta.bindValue(2, datos.at(2)); // cantidad
  consulta.bindValue(3, datos.at(3)); // idTiposRentrada
  consulta.bindValue(4, datos.at(4)); // descripcion
  consulta.bindValue(5, usuario);     // usuario
  if (consulta.exec())
    return true;
  return false;
}

/**
 * @brief Recupera la configuración del ticket desde la base de datos.
 *
 * Devuelve una lista con los siguientes campos en orden:
 * 0 - cabecera (texto de cabecera del ticket)
 * 1 - pie (texto del pie del ticket)
 * 2 - promocion (ruta de la imagen de cabecera del ticket)
 * 3 - ruta (ruta de la impresora de tickets)
 * 4 - codApertura (código de apertura del cajón)
 * 5 - codCorte (código de corte del papel)
 * 6 - imagenPromo (ruta de la imagen promocional al final del ticket)
 *
 * @return QStringList con los valores de configuración
 */
QStringList baseDatos::recuperarConfigTicket(QString base) {
  QStringList configTicket;
  QSqlQuery consulta(QSqlDatabase::database(base));
  if (!consulta.exec("SELECT * FROM configTicket")) {
    qDebug() << consulta.lastError();
    return configTicket;
  }
  consulta.first();
  configTicket << consulta.value("cabecera").toString();
  configTicket << consulta.value("pie").toString();
  configTicket << consulta.value("promocion").toString();
  configTicket << consulta.value("ruta").toString();
  configTicket << consulta.value("codApertura").toString();
  configTicket << consulta.value("codCorte").toString();
  // Nuevo campo: ruta de la imagen promocional que se imprime al final del
  // ticket
  configTicket << consulta.value("imagenPromo").toString();
  configTicket << consulta.value("boolPromocion").toString();
  return configTicket;
}

bool baseDatos::ticketPromo(QString base) {
  QSqlQuery consulta(QSqlDatabase::database(base));
  if (!consulta.exec("SELECT boolPromocion FROM tienda.configTicket"))
    return false;
  consulta.first();
  return true;
}

/**
 * @brief Graba la configuración del ticket en la base de datos.
 *
 * Recibe una lista con los campos en el siguiente orden:
 * 0 - cabecera, 1 - pie, 2 - promocion (imagen cabecera),
 * 3 - boolPromocion, 4 - ruta impresora, 5 - codApertura,
 * 6 - codCorte, 7 - imagenPromo (imagen promocional)
 *
 * @param configTicket Lista de valores a grabar
 * @return true si se grabó correctamente, false en caso de error
 */
bool baseDatos::grabarConfiguracionTicket(QStringList configTicket) {
  QSqlQuery consulta(QSqlDatabase::database(conf->getConexionLocal()));
  consulta.prepare(
      "UPDATE configTicket SET cabecera = ? , pie = ? , promocion = ? , "
      "boolPromocion = ? , ruta = ? , codApertura = ? , codCorte = ? , "
      "imagenPromo = ? WHERE id = 1");
  consulta.bindValue(0, configTicket.at(0));
  consulta.bindValue(1, configTicket.at(1));
  consulta.bindValue(2, configTicket.at(2));
  consulta.bindValue(3, configTicket.at(3));
  consulta.bindValue(4, configTicket.at(4));
  consulta.bindValue(5, configTicket.at(5));
  consulta.bindValue(6, configTicket.at(6));
  // Nuevo campo: ruta de la imagen promocional
  consulta.bindValue(7, configTicket.at(7));
  if (consulta.exec())
    return true;
  qDebug() << consulta.lastError().text();
  return false;
}

bool baseDatos::crearPedido(QString proveedor, QString nPedido, QString fecha,
                            QString base) {
  QSqlQuery consulta(QSqlDatabase::database(base));
  consulta.prepare("INSERT INTO albaranes_tmp (idProveedor , npedido, "
                   "fechaPedido) VALUES (?,?,?)");
  consulta.bindValue(0, proveedor);
  consulta.bindValue(1, nPedido);
  consulta.bindValue(2, fecha);
  if (!consulta.exec()) {
    qDebug() << consulta.lastError();
    return false;
  } else {
    qDebug() << "Articulo insertado";
    return true;
  }
}

bool baseDatos::borrarPedido(QString base, QString numeroPedido) {
  // Se utiliza una consulta preparada para buscar y eliminar el pedido temporal y sus líneas asociadas
  QSqlQuery consulta(QSqlDatabase::database(base));
  consulta.prepare("SELECT id FROM albaranes_tmp WHERE id = ?");
  consulta.bindValue(0, numeroPedido);
  consulta.exec();
  if (consulta.next()) {
    consulta.prepare("DELETE FROM lineaspedido_tmp WHERE idPedido = ?");
    consulta.bindValue(0, numeroPedido);
    consulta.exec();
    consulta.prepare("DELETE FROM albaranes_tmp WHERE id = ?");
    consulta.bindValue(0, numeroPedido);
    consulta.exec();

    return true;
  } else {
    return false;
  }
}

bool baseDatos::grabarLineaPedido(QString base, QStringList datos) {
  QSqlQuery consulta(QSqlDatabase::database(base));
  consulta.prepare("INSERT INTO lineaspedido_tmp VALUES "
                   "(NULL,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)");
  for (int i = 0; i < datos.length(); ++i) {
    consulta.bindValue(i, datos.at(i));
  }
  if (consulta.exec())
    return true;
  qDebug() << consulta.lastError().text();
  return false;
}
bool baseDatos::modificarLineaPedido(QString base, QStringList datos) {
  QSqlQuery consulta(QSqlDatabase::database(base));
  consulta.prepare(
      "UPDATE lineaspedido_tmp SET idPedido = ? ,"
      "cod = ? ,descripcion = ? , cantidad = ? , bonificacion = ? , lote = ? , "
      "fc = ? , costo = ? , descuento1 = ? ,base = ? , tipoIva = ? ,totalbase "
      "= ? ,"
      "iva= ? , re = ? , pvp = ? WHERE id= ? ");
  for (int i = 0; i < datos.length(); ++i) {
    consulta.bindValue(i, datos.at(i));
  }
  if (consulta.exec())
    return true;
  qDebug() << consulta.lastError().text();
  return false;
}

QStringList baseDatos::listadoPrestamistas() {
  QSqlQuery consulta(QSqlDatabase::database(conf->getConexionLocal()));
  QStringList prestamistas;
  consulta.exec("SELECT nombre FROM prestamistas");
  while (consulta.next()) {
    prestamistas << consulta.value("nombre").toString();
  }
  return prestamistas;
}

QStringList baseDatos::datosFactura(QSqlDatabase db, QString nFactura) {
  QStringList datos;
  datos.clear();

  // Consultar primero en la tabla de facturas
  QSqlQuery consulta(db);
  consulta.prepare("SELECT nFactura, DATE_FORMAT(fechaFactura, '%Y-%m-%d') AS fecha_str, "
                   "idProveedor, totalBase, totalIva, totalRe, total, "
                   "DATE_FORMAT(vencimiento, '%Y-%m-%d') AS vencimiento_str, pagada, notas "
                   "FROM facturas WHERE nFactura = ?");
  consulta.bindValue(0, nFactura);
  if (consulta.exec() && consulta.next()) {
    datos << consulta.value("nFactura").toString();
    datos << consulta.value("fecha_str").toString();
    datos << nombreProveedor(consulta.value("idProveedor").toString(), conf ? conf->getConexionLocal() : "DB");
    datos << QString::number(consulta.value("totalBase").toDouble(), 'f', 2);
    datos << QString::number(consulta.value("totalIva").toDouble(), 'f', 2);
    datos << QString::number(consulta.value("totalRe").toDouble(), 'f', 2);
    datos << QString::number(consulta.value("total").toDouble(), 'f', 2);
    datos << consulta.value("vencimiento_str").toString();
    datos << consulta.value("pagada").toString();
    datos << consulta.value("notas").toString();
    return datos;
  }

  // Si no se encuentra en facturas, buscar en albaranes
  QSqlQuery consultaAlb(db);
  consultaAlb.prepare("SELECT nFactura, DATE_FORMAT(fechaFactura, '%Y-%m-%d') AS fecha_str, "
                      "idProveedor, totalBase, totalIva, totalRe, total, "
                      "facturada, idFactura, notas "
                      "FROM albaranes WHERE nFactura = ?");
  consultaAlb.bindValue(0, nFactura);
  if (consultaAlb.exec() && consultaAlb.next()) {
    datos << consultaAlb.value("nFactura").toString();
    datos << consultaAlb.value("fecha_str").toString();
    datos << nombreProveedor(consultaAlb.value("idProveedor").toString(), conf ? conf->getConexionLocal() : "DB");
    datos << QString::number(consultaAlb.value("totalBase").toDouble(), 'f', 2);
    datos << QString::number(consultaAlb.value("totalIva").toDouble(), 'f', 2);
    datos << QString::number(consultaAlb.value("totalRe").toDouble(), 'f', 2);
    datos << QString::number(consultaAlb.value("total").toDouble(), 'f', 2);
    datos << consultaAlb.value("facturada").toString();
    datos << consultaAlb.value("idFactura").toString();
    datos << consultaAlb.value("notas").toString();
    return datos;
  }

  return datos;
}

float baseDatos::sumarIvasPedido(QString base, QString idPedido,
                                 QString tipoIva) {
  QSqlQuery consulta(QSqlDatabase::database(base));
  consulta.prepare("SELECT sum(iva) FROM lineaspedido_tmp WHERE idPedido = ? "
                   "AND tipoIva = ?");
  consulta.bindValue(0, idPedido);
  consulta.bindValue(1, tipoIva);
  consulta.exec();
  consulta.first();
  return consulta.value(0).toFloat();
}

float baseDatos::sumarRePedido(QString base, QString idPedido,
                               QString tipoIva) {
  QSqlQuery consulta(QSqlDatabase::database(base));
  consulta.prepare("SELECT sum(re) FROM lineaspedido_tmp WHERE idPedido = ? "
                   "AND tipoIva = ?");
  consulta.bindValue(0, idPedido);
  consulta.bindValue(1, tipoIva);
  consulta.exec();
  consulta.first();
  return consulta.value(0).toFloat();
}

float baseDatos::sumarBasesPedido(QString base, QString idPedido,
                                  QString tipoIva) {
  QSqlQuery consulta(QSqlDatabase::database(base));
  consulta.prepare(
      "SELECT sum(totalbase) FROM lineaspedido_tmp WHERE idPedido = ? "
      "AND tipoIva = ?");
  consulta.bindValue(0, idPedido);
  consulta.bindValue(1, tipoIva);
  consulta.exec();
  consulta.first();
  return consulta.value(0).toFloat();
}

bool baseDatos::borrarLineaPedido(QString base, QString idLinea) {
  QSqlQuery consulta(QSqlDatabase::database(base));
  consulta.prepare("DELETE FROM `lineaspedido_tmp` WHERE `lineaspedido_tmp`.`id` = ?");
  consulta.bindValue(0, idLinea);
  if (consulta.exec()) {
    qDebug() << "CORRECTO" << consulta.lastError();

    return true;
  }
  qDebug() << "ERROR" << consulta.lastError();

  return false;
}

bool baseDatos::contabilizarPedido(QString base, QStringList datos) {
  QSqlQuery consulta(QSqlDatabase::database(base));
  
  // Utilizar campos explícitos para soportar de forma robusta la columna 'notas' opcional
  if (datos.length() == 12) {
    consulta.prepare("INSERT INTO pedidos (idProveedor, npedido, fechaPedido, nLineas, nArticulos, descuento, totalbase, totaliva, totalre, total, nFactura, notas) VALUES (?,?,?,?,?,?,?,?,?,?,?,?)");
  } else {
    consulta.prepare("INSERT INTO pedidos (idProveedor, npedido, fechaPedido, nLineas, nArticulos, descuento, totalbase, totaliva, totalre, total, nFactura) VALUES (?,?,?,?,?,?,?,?,?,?,?)");
  }

  for (int i = 0; i < datos.length(); ++i) {
    consulta.bindValue(i, datos.at(i));
  }
  if (consulta.exec())
    return true;
  qDebug() << consulta.lastError().text();
  return false;
}

bool baseDatos::grabarFactura(QString base, QStringList datos) {
  QSqlQuery consulta(QSqlDatabase::database(base));
  qDebug() << datos;
  
  // Utilizar campos explícitos para soportar de forma robusta la columna 'notas' opcional
  if (datos.length() == 10) {
    consulta.prepare("INSERT INTO facturas (nFactura, fechaFactura, idProveedor, totalBase, totalIva, totalRe, total, vencimiento, pagada, notas) VALUES (?,?,?,?,?,?,?,?,?,?)");
  } else {
    consulta.prepare("INSERT INTO facturas (nFactura, fechaFactura, idProveedor, totalBase, totalIva, totalRe, total, vencimiento, pagada) VALUES (?,?,?,?,?,?,?,?,?)");
  }

  for (int i = 0; i < datos.length(); ++i) {
    consulta.bindValue(i, datos.at(i));
  }
  if (consulta.exec()) {
    qDebug() << "GRABANDO FACTURA";
    return true;
  }
  qDebug() << " ERROR GRABANDO FACTURA" << consulta.lastError().text();
  return false;
}

bool baseDatos::grabarAlbaran(QString base, QStringList datos) {
  QSqlQuery consulta(QSqlDatabase::database(base));
  
  // Utilizar campos explícitos para soportar de forma robusta la columna 'notas' opcional
  if (datos.length() == 10) {
    consulta.prepare("INSERT INTO albaranes (nFactura, fechaFactura, idProveedor, totalBase, totalIva, totalRe, total, facturada, idFactura, notas) VALUES (?,?,?,?,?,?,?,?,?,?)");
  } else {
    consulta.prepare("INSERT INTO albaranes (nFactura, fechaFactura, idProveedor, totalBase, totalIva, totalRe, total, facturada, idFactura) VALUES (?,?,?,?,?,?,?,?,?)");
  }

  for (int i = 0; i < datos.length(); ++i) {
    consulta.bindValue(i, datos.at(i));
  }
  if (consulta.exec())
    return true;
  qDebug() << consulta.lastError().text();
  return false;
}

bool baseDatos::borrarAlbaranTmp(QString idAlbaran) {
  QSqlQuery consulta(QSqlDatabase::database(conf->getConexionLocal()));
  consulta.prepare("DELETE FROM albaranes_tmp WHERE id = ?");
  consulta.bindValue(0, idAlbaran);
  if (consulta.exec())
    return true;
  qDebug() << consulta.lastError().text();
  return false;
}

/**
 * @brief Cambia el proveedor de un documento (factura o albarán) y actualiza pedidos y líneas asociadas.
 * @param base Nombre de la conexión a la base de datos.
 * @param nDoc Número del documento o factura.
 * @param idProveedorViejo ID del proveedor actual (puede estar vacío).
 * @param idProveedorNuevo ID del nuevo proveedor a asignar.
 * @return true si se actualizó correctamente bajo transacción, false en caso de error.
 */
bool baseDatos::cambiarProveedorFactura(QString base, QString nDoc, QString idProveedorViejo, QString idProveedorNuevo, int idTiendaOverride) {
  QSqlDatabase db = QSqlDatabase::database(base);
  if (!db.isOpen()) {
    qDebug() << "Error: Base de datos no abierta en cambiarProveedorFactura";
    return false;
  }

  if (!db.transaction()) {
    qDebug() << "Error iniciando transacción en cambiarProveedorFactura:" << db.lastError().text();
    return false;
  }

  // 1. Actualizar tabla facturas
  QSqlQuery qFacturas(db);
  if (!idProveedorViejo.isEmpty()) {
    qFacturas.prepare("UPDATE facturas SET idProveedor = ? WHERE nFactura = ? AND idProveedor = ?");
    qFacturas.bindValue(0, idProveedorNuevo);
    qFacturas.bindValue(1, nDoc);
    qFacturas.bindValue(2, idProveedorViejo);
  } else {
    qFacturas.prepare("UPDATE facturas SET idProveedor = ? WHERE nFactura = ?");
    qFacturas.bindValue(0, idProveedorNuevo);
    qFacturas.bindValue(1, nDoc);
  }
  if (!qFacturas.exec()) {
    qDebug() << "Error al actualizar facturas:" << qFacturas.lastError().text();
    db.rollback();
    return false;
  }

  // 2. Actualizar tabla albaranes
  QSqlQuery qAlbaranes(db);
  if (!idProveedorViejo.isEmpty()) {
    qAlbaranes.prepare("UPDATE albaranes SET idProveedor = ? WHERE nFactura = ? AND idProveedor = ?");
    qAlbaranes.bindValue(0, idProveedorNuevo);
    qAlbaranes.bindValue(1, nDoc);
    qAlbaranes.bindValue(2, idProveedorViejo);
  } else {
    qAlbaranes.prepare("UPDATE albaranes SET idProveedor = ? WHERE nFactura = ?");
    qAlbaranes.bindValue(0, idProveedorNuevo);
    qAlbaranes.bindValue(1, nDoc);
  }
  if (!qAlbaranes.exec()) {
    qDebug() << "Error al actualizar albaranes:" << qAlbaranes.lastError().text();
    db.rollback();
    return false;
  }

  // 3. Actualizar tabla pedidos
  QSqlQuery qPedidos(db);
  if (!idProveedorViejo.isEmpty()) {
    qPedidos.prepare("UPDATE pedidos SET idProveedor = ? WHERE (npedido = ? OR nFactura = ?) AND idProveedor = ?");
    qPedidos.bindValue(0, idProveedorNuevo);
    qPedidos.bindValue(1, nDoc);
    qPedidos.bindValue(2, nDoc);
    qPedidos.bindValue(3, idProveedorViejo);
  } else {
    qPedidos.prepare("UPDATE pedidos SET idProveedor = ? WHERE (npedido = ? OR nFactura = ?)");
    qPedidos.bindValue(0, idProveedorNuevo);
    qPedidos.bindValue(1, nDoc);
    qPedidos.bindValue(2, nDoc);
  }
  if (!qPedidos.exec()) {
    qDebug() << "Error al actualizar pedidos:" << qPedidos.lastError().text();
    db.rollback();
    return false;
  }

  // 4. Actualizar tabla lineaspedido (la columna es nDocumento, no tiene npedido)
  QSqlQuery qLineas(db);
  if (!idProveedorViejo.isEmpty()) {
    qLineas.prepare("UPDATE lineaspedido SET idProveedor = ? WHERE nDocumento = ? AND idProveedor = ?");
    qLineas.bindValue(0, idProveedorNuevo);
    qLineas.bindValue(1, nDoc);
    qLineas.bindValue(2, idProveedorViejo);
  } else {
    qLineas.prepare("UPDATE lineaspedido SET idProveedor = ? WHERE nDocumento = ?");
    qLineas.bindValue(0, idProveedorNuevo);
    qLineas.bindValue(1, nDoc);
  }
  if (!qLineas.exec()) {
    qDebug() << "Error al actualizar lineaspedido:" << qLineas.lastError().text();
    db.rollback();
    return false;
  }

  // 5. Actualizar albaranes_tmp si hubiera albarán temporal pendiente
  QSqlQuery qAlbaranesTmp(db);
  if (!idProveedorViejo.isEmpty()) {
    qAlbaranesTmp.prepare("UPDATE albaranes_tmp SET idProveedor = ? WHERE npedido = ? AND idProveedor = ?");
    qAlbaranesTmp.bindValue(0, idProveedorNuevo);
    qAlbaranesTmp.bindValue(1, nDoc);
    qAlbaranesTmp.bindValue(2, idProveedorViejo);
  } else {
    qAlbaranesTmp.prepare("UPDATE albaranes_tmp SET idProveedor = ? WHERE npedido = ?");
    qAlbaranesTmp.bindValue(0, idProveedorNuevo);
    qAlbaranesTmp.bindValue(1, nDoc);
  }
  if (!qAlbaranesTmp.exec()) {
    qDebug() << "Error al actualizar albaranes_tmp:" << qAlbaranesTmp.lastError().text();
    db.rollback();
    return false;
  }

  if (!db.commit()) {
    qDebug() << "Error al confirmar transacción en cambiarProveedorFactura:" << db.lastError().text();
    db.rollback();
    return false;
  }

  // 6. Actualizar inmediatamente en la nube si está conectada (filtrando por id_tienda)
  if (QSqlDatabase::contains(SyncManager::CONEXION_NUBE) &&
      QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen()) {
    QSqlDatabase dbNube = QSqlDatabase::database(SyncManager::CONEXION_NUBE);
    int idTienda = (idTiendaOverride > 0) ? idTiendaOverride : (conf ? conf->getIdTienda() : 1);

    QSqlQuery qFacNube(dbNube);
    if (!idProveedorViejo.isEmpty()) {
      qFacNube.prepare("UPDATE facturas_nube SET idProveedor = ? WHERE id_tienda = ? AND nFactura = ? AND idProveedor = ?");
      qFacNube.bindValue(0, idProveedorNuevo);
      qFacNube.bindValue(1, idTienda);
      qFacNube.bindValue(2, nDoc);
      qFacNube.bindValue(3, idProveedorViejo);
    } else {
      qFacNube.prepare("UPDATE facturas_nube SET idProveedor = ? WHERE id_tienda = ? AND nFactura = ?");
      qFacNube.bindValue(0, idProveedorNuevo);
      qFacNube.bindValue(1, idTienda);
      qFacNube.bindValue(2, nDoc);
    }
    qFacNube.exec();

    QSqlQuery qAlbNube(dbNube);
    if (!idProveedorViejo.isEmpty()) {
      qAlbNube.prepare("UPDATE albaranes_nube SET idProveedor = ? WHERE id_tienda = ? AND nFactura = ? AND idProveedor = ?");
      qAlbNube.bindValue(0, idProveedorNuevo);
      qAlbNube.bindValue(1, idTienda);
      qAlbNube.bindValue(2, nDoc);
      qAlbNube.bindValue(3, idProveedorViejo);
    } else {
      qAlbNube.prepare("UPDATE albaranes_nube SET idProveedor = ? WHERE id_tienda = ? AND nFactura = ?");
      qAlbNube.bindValue(0, idProveedorNuevo);
      qAlbNube.bindValue(1, idTienda);
      qAlbNube.bindValue(2, nDoc);
    }
    qAlbNube.exec();

    QSqlQuery qPedNube(dbNube);
    if (!idProveedorViejo.isEmpty()) {
      qPedNube.prepare("UPDATE pedidos_nube SET idProveedor = ? WHERE id_tienda = ? AND (npedido = ? OR nFactura = ?) AND idProveedor = ?");
      qPedNube.bindValue(0, idProveedorNuevo);
      qPedNube.bindValue(1, idTienda);
      qPedNube.bindValue(2, nDoc);
      qPedNube.bindValue(3, nDoc);
      qPedNube.bindValue(4, idProveedorViejo);
    } else {
      qPedNube.prepare("UPDATE pedidos_nube SET idProveedor = ? WHERE id_tienda = ? AND (npedido = ? OR nFactura = ?)");
      qPedNube.bindValue(0, idProveedorNuevo);
      qPedNube.bindValue(1, idTienda);
      qPedNube.bindValue(2, nDoc);
      qPedNube.bindValue(3, nDoc);
    }
    qPedNube.exec();

    QSqlQuery qLinNube(dbNube);
    if (!idProveedorViejo.isEmpty()) {
      qLinNube.prepare("UPDATE lineaspedido_nube SET idProveedor = ? WHERE id_tienda = ? AND nDocumento = ? AND idProveedor = ?");
      qLinNube.bindValue(0, idProveedorNuevo);
      qLinNube.bindValue(1, idTienda);
      qLinNube.bindValue(2, nDoc);
      qLinNube.bindValue(3, idProveedorViejo);
    } else {
      qLinNube.prepare("UPDATE lineaspedido_nube SET idProveedor = ? WHERE id_tienda = ? AND nDocumento = ?");
      qLinNube.bindValue(0, idProveedorNuevo);
      qLinNube.bindValue(1, idTienda);
      qLinNube.bindValue(2, nDoc);
    }
    qLinNube.exec();
  }

  // Registrar auditoría en el log de actividades
  insertarLog(base, "Modificación", conf->getUsuario(),
              QString("Cambio de proveedor para documento %1 (De ID %2 a ID %3)")
                  .arg(nDoc, idProveedorViejo, idProveedorNuevo));

  return true;
}

/**
 * @brief Convierte una factura en albarán de compra (reclasificación 1 a 1).
 * @param base Nombre de la conexión a la base de datos.
 * @param nFactura Número de la factura a convertir.
 * @param idProveedor ID del proveedor asignado a la factura.
 * @param nuevoNDoc Nuevo número que tendrá el albarán.
 * @param fecha Fecha del documento en formato yyyy-MM-dd.
 * @param notas Notas u observaciones del documento.
 * @return true si la operación se completó correctamente bajo transacción, false en caso contrario.
 */
bool baseDatos::convertirFacturaAAlbaran(QString base, const QString &nFactura, const QString &idProveedor,
                                        const QString &nuevoNDoc, const QString &fecha, const QString &notas,
                                        int idTiendaOverride)
{
    QSqlDatabase db = QSqlDatabase::database(base);
    if (!db.isOpen()) {
        qDebug() << "convertirFacturaAAlbaran: BD no abierta";
        return false;
    }

    // 1. Obtener los importes actuales de la factura
    QSqlQuery qSel(db);
    qSel.prepare("SELECT id, totalBase, totalIva, totalRe, total FROM facturas WHERE nFactura = ? AND idProveedor = ? LIMIT 1");
    qSel.bindValue(0, nFactura);
    qSel.bindValue(1, idProveedor);
    if (!qSel.exec() || !qSel.next()) {
        qDebug() << "convertirFacturaAAlbaran: no se encontró la factura" << nFactura << qSel.lastError().text();
        return false;
    }

    int idOriginal = qSel.value("id").toInt();
    double totalBase = qSel.value("totalBase").toDouble();
    double totalIva = qSel.value("totalIva").toDouble();
    double totalRe = qSel.value("totalRe").toDouble();
    double total = qSel.value("total").toDouble();

    // 2. Verificar que no exista ya un albarán con el nuevo número para este proveedor
    QSqlQuery qCheck(db);
    qCheck.prepare("SELECT COUNT(*) FROM albaranes WHERE nFactura = ? AND idProveedor = ?");
    qCheck.bindValue(0, nuevoNDoc);
    qCheck.bindValue(1, idProveedor);
    if (qCheck.exec() && qCheck.next() && qCheck.value(0).toInt() > 0) {
        qDebug() << "convertirFacturaAAlbaran: ya existe albarán con número" << nuevoNDoc;
        return false;
    }

    if (!db.transaction()) {
        qDebug() << "convertirFacturaAAlbaran: error iniciando transacción:" << db.lastError().text();
        return false;
    }

    // 3. Insertar registro en albaranes (facturada = 0, idFactura = '0')
    QSqlQuery qIns(db);
    qIns.prepare("INSERT INTO albaranes (nFactura, fechaFactura, idProveedor, totalBase, totalIva, totalRe, total, facturada, idFactura, notas) "
                 "VALUES (?, ?, ?, ?, ?, ?, ?, 0, '0', ?)");
    qIns.bindValue(0, nuevoNDoc);
    qIns.bindValue(1, fecha);
    qIns.bindValue(2, idProveedor);
    qIns.bindValue(3, totalBase);
    qIns.bindValue(4, totalIva);
    qIns.bindValue(5, totalRe);
    qIns.bindValue(6, total);
    qIns.bindValue(7, notas);
    if (!qIns.exec()) {
        qDebug() << "convertirFacturaAAlbaran: error al insertar albarán:" << qIns.lastError().text();
        db.rollback();
        return false;
    }
    int nuevoIdAlbaran = qIns.lastInsertId().toInt();

    // 4. Eliminar el registro original de la tabla facturas
    QSqlQuery qDel(db);
    qDel.prepare("DELETE FROM facturas WHERE id = ?");
    qDel.bindValue(0, idOriginal);
    if (!qDel.exec()) {
        qDebug() << "convertirFacturaAAlbaran: error al eliminar factura:" << qDel.lastError().text();
        db.rollback();
        return false;
    }

    // 5. Desvincular cualquier albarán que estuviese agrupado bajo esta factura
    QSqlQuery qDesv(db);
    qDesv.prepare("UPDATE albaranes SET idFactura = '0', facturada = 0 WHERE idFactura = ? AND idProveedor = ?");
    qDesv.bindValue(0, nFactura);
    qDesv.bindValue(1, idProveedor);
    if (!qDesv.exec()) {
        qDebug() << "convertirFacturaAAlbaran: error desvinculando albaranes:" << qDesv.lastError().text();
        db.rollback();
        return false;
    }

    // 6. Actualizar pedidos: un albarán tiene nFactura = '0'
    QSqlQuery qPed(db);
    qPed.prepare("UPDATE pedidos SET npedido = ?, nFactura = '0' WHERE (npedido = ? OR nFactura = ?) AND idProveedor = ?");
    qPed.bindValue(0, nuevoNDoc);
    qPed.bindValue(1, nFactura);
    qPed.bindValue(2, nFactura);
    qPed.bindValue(3, idProveedor);
    if (!qPed.exec()) {
        qDebug() << "convertirFacturaAAlbaran: error al actualizar pedidos:" << qPed.lastError().text();
        db.rollback();
        return false;
    }

    // 7. Si el número de documento cambió, actualizar también lineaspedido
    if (nuevoNDoc != nFactura) {
        QSqlQuery qLin(db);
        qLin.prepare("UPDATE lineaspedido SET nDocumento = ? WHERE nDocumento = ? AND idProveedor = ?");
        qLin.bindValue(0, nuevoNDoc);
        qLin.bindValue(1, nFactura);
        qLin.bindValue(2, idProveedor);
        if (!qLin.exec()) {
            qDebug() << "convertirFacturaAAlbaran: error al actualizar lineaspedido:" << qLin.lastError().text();
            db.rollback();
            return false;
        }
    }

    if (!db.commit()) {
        qDebug() << "convertirFacturaAAlbaran: error en commit:" << db.lastError().text();
        db.rollback();
        return false;
    }

    // 8. Actualizar base de datos de la nube si está configurada y conectada (filtrando por id_tienda)
    if (QSqlDatabase::contains(SyncManager::CONEXION_NUBE) &&
        QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen()) {
        QSqlDatabase dbNube = QSqlDatabase::database(SyncManager::CONEXION_NUBE);
        int idTienda = (idTiendaOverride > 0) ? idTiendaOverride : (conf ? conf->getIdTienda() : 1);

        QSqlQuery qDelFacNube(dbNube);
        qDelFacNube.prepare("DELETE FROM facturas_nube WHERE id_tienda = ? AND id_local = ?");
        qDelFacNube.bindValue(0, idTienda);
        qDelFacNube.bindValue(1, idOriginal);
        qDelFacNube.exec();

        QSqlQuery qDesvNube(dbNube);
        qDesvNube.prepare("UPDATE albaranes_nube SET idFactura = '0', facturada = 0 WHERE id_tienda = ? AND idFactura = ? AND idProveedor = ?");
        qDesvNube.bindValue(0, idTienda);
        qDesvNube.bindValue(1, nFactura);
        qDesvNube.bindValue(2, idProveedor);
        qDesvNube.exec();

        if (nuevoIdAlbaran > 0) {
            QSqlQuery qInsAlbNube(dbNube);
            qInsAlbNube.prepare("INSERT INTO albaranes_nube (id_tienda, id_local, nFactura, fechaFactura, idProveedor, "
                                "totalBase, totalIva, totalRe, total, facturada, idFactura, notas) "
                                "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, 0, '0', ?) "
                                "ON DUPLICATE KEY UPDATE nFactura=VALUES(nFactura), fechaFactura=VALUES(fechaFactura), "
                                "idProveedor=VALUES(idProveedor), totalBase=VALUES(totalBase), totalIva=VALUES(totalIva), "
                                "totalRe=VALUES(totalRe), total=VALUES(total), facturada=0, idFactura='0', notas=VALUES(notas)");
            qInsAlbNube.bindValue(0, idTienda);
            qInsAlbNube.bindValue(1, nuevoIdAlbaran);
            qInsAlbNube.bindValue(2, nuevoNDoc);
            qInsAlbNube.bindValue(3, fecha);
            qInsAlbNube.bindValue(4, idProveedor);
            qInsAlbNube.bindValue(5, totalBase);
            qInsAlbNube.bindValue(6, totalIva);
            qInsAlbNube.bindValue(7, totalRe);
            qInsAlbNube.bindValue(8, total);
            qInsAlbNube.bindValue(9, notas);
            qInsAlbNube.exec();
        }

        QSqlQuery qPedNube(dbNube);
        qPedNube.prepare("UPDATE pedidos_nube SET npedido = ?, nFactura = '0' "
                         "WHERE id_tienda = ? AND (npedido = ? OR nFactura = ?) AND idProveedor = ?");
        qPedNube.bindValue(0, nuevoNDoc);
        qPedNube.bindValue(1, idTienda);
        qPedNube.bindValue(2, nFactura);
        qPedNube.bindValue(3, nFactura);
        qPedNube.bindValue(4, idProveedor);
        qPedNube.exec();

        if (nuevoNDoc != nFactura) {
            QSqlQuery qLinNube(dbNube);
            qLinNube.prepare("UPDATE lineaspedido_nube SET nDocumento = ? "
                             "WHERE id_tienda = ? AND nDocumento = ? AND idProveedor = ?");
            qLinNube.bindValue(0, nuevoNDoc);
            qLinNube.bindValue(1, idTienda);
            qLinNube.bindValue(2, nFactura);
            qLinNube.bindValue(3, idProveedor);
            qLinNube.exec();
        }
    }

    // Registrar auditoría en logs
    insertarLog(base, "Modificación", conf->getUsuario(),
                QString("Conversión de Factura %1 a Albarán %2 para Proveedor ID %3")
                    .arg(nFactura, nuevoNDoc, idProveedor));

    return true;
}

/**
 * @brief Convierte un albarán en factura de compra (reclasificación 1 a 1).
 * @param base Nombre de la conexión a la base de datos.
 * @param nAlbaran Número del albarán a convertir.
 * @param idProveedor ID del proveedor asignado al albarán.
 * @param nuevoNDoc Nuevo número que tendrá la factura.
 * @param fecha Fecha del documento en formato yyyy-MM-dd.
 * @param vencimiento Fecha de vencimiento de la factura en formato yyyy-MM-dd.
 * @param pagada Indicador de factura pagada (1) o pendiente (0).
 * @param notas Notas u observaciones del documento.
 * @return true si la operación se completó correctamente bajo transacción, false en caso contrario.
 */
bool baseDatos::convertirAlbaranAFactura(QString base, const QString &nAlbaran, const QString &idProveedor,
                                        const QString &nuevoNDoc, const QString &fecha, const QString &vencimiento,
                                        int pagada, const QString &notas, int idTiendaOverride)
{
    QSqlDatabase db = QSqlDatabase::database(base);
    if (!db.isOpen()) {
        qDebug() << "convertirAlbaranAFactura: BD no abierta";
        return false;
    }

    // 1. Obtener los importes actuales del albarán
    QSqlQuery qSel(db);
    qSel.prepare("SELECT id, totalBase, totalIva, totalRe, total FROM albaranes WHERE nFactura = ? AND idProveedor = ? LIMIT 1");
    qSel.bindValue(0, nAlbaran);
    qSel.bindValue(1, idProveedor);
    if (!qSel.exec() || !qSel.next()) {
        qDebug() << "convertirAlbaranAFactura: no se encontró el albarán" << nAlbaran << qSel.lastError().text();
        return false;
    }

    int idOriginal = qSel.value("id").toInt();
    double totalBase = qSel.value("totalBase").toDouble();
    double totalIva = qSel.value("totalIva").toDouble();
    double totalRe = qSel.value("totalRe").toDouble();
    double total = qSel.value("total").toDouble();

    // 2. Verificar que no exista ya una factura con el nuevo número para este proveedor
    QSqlQuery qCheck(db);
    qCheck.prepare("SELECT COUNT(*) FROM facturas WHERE nFactura = ? AND idProveedor = ?");
    qCheck.bindValue(0, nuevoNDoc);
    qCheck.bindValue(1, idProveedor);
    if (qCheck.exec() && qCheck.next() && qCheck.value(0).toInt() > 0) {
        qDebug() << "convertirAlbaranAFactura: ya existe factura con número" << nuevoNDoc;
        return false;
    }

    if (!db.transaction()) {
        qDebug() << "convertirAlbaranAFactura: error iniciando transacción:" << db.lastError().text();
        return false;
    }

    // 3. Insertar registro en la tabla facturas
    QSqlQuery qIns(db);
    qIns.prepare("INSERT INTO facturas (nFactura, fechaFactura, idProveedor, totalBase, totalIva, totalRe, total, vencimiento, pagada, notas) "
                 "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)");
    qIns.bindValue(0, nuevoNDoc);
    qIns.bindValue(1, fecha);
    qIns.bindValue(2, idProveedor);
    qIns.bindValue(3, totalBase);
    qIns.bindValue(4, totalIva);
    qIns.bindValue(5, totalRe);
    qIns.bindValue(6, total);
    qIns.bindValue(7, vencimiento);
    qIns.bindValue(8, pagada);
    qIns.bindValue(9, notas);
    if (!qIns.exec()) {
        qDebug() << "convertirAlbaranAFactura: error al insertar factura:" << qIns.lastError().text();
        db.rollback();
        return false;
    }
    int nuevoIdFactura = qIns.lastInsertId().toInt();

    // 4. Eliminar el registro original de la tabla albaranes
    QSqlQuery qDel(db);
    qDel.prepare("DELETE FROM albaranes WHERE id = ?");
    qDel.bindValue(0, idOriginal);
    if (!qDel.exec()) {
        qDebug() << "convertirAlbaranAFactura: error al eliminar albarán:" << qDel.lastError().text();
        db.rollback();
        return false;
    }

    // 5. Actualizar pedidos: para facturas, nFactura = nuevoNDoc, npedido = nuevoNDoc
    QSqlQuery qPed(db);
    qPed.prepare("UPDATE pedidos SET npedido = ?, nFactura = ? WHERE (npedido = ? OR nFactura = ?) AND idProveedor = ?");
    qPed.bindValue(0, nuevoNDoc);
    qPed.bindValue(1, nuevoNDoc);
    qPed.bindValue(2, nAlbaran);
    qPed.bindValue(3, nAlbaran);
    qPed.bindValue(4, idProveedor);
    if (!qPed.exec()) {
        qDebug() << "convertirAlbaranAFactura: error al actualizar pedidos:" << qPed.lastError().text();
        db.rollback();
        return false;
    }

    // 6. Si el número de documento cambió, actualizar también lineaspedido
    if (nuevoNDoc != nAlbaran) {
        QSqlQuery qLin(db);
        qLin.prepare("UPDATE lineaspedido SET nDocumento = ? WHERE nDocumento = ? AND idProveedor = ?");
        qLin.bindValue(0, nuevoNDoc);
        qLin.bindValue(1, nAlbaran);
        qLin.bindValue(2, idProveedor);
        if (!qLin.exec()) {
            qDebug() << "convertirAlbaranAFactura: error al actualizar lineaspedido:" << qLin.lastError().text();
            db.rollback();
            return false;
        }
    }

    if (!db.commit()) {
        qDebug() << "convertirAlbaranAFactura: error en commit:" << db.lastError().text();
        db.rollback();
        return false;
    }

    // 7. Actualizar base de datos de la nube si está configurada y conectada (filtrando por id_tienda)
    if (QSqlDatabase::contains(SyncManager::CONEXION_NUBE) &&
        QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen()) {
        QSqlDatabase dbNube = QSqlDatabase::database(SyncManager::CONEXION_NUBE);
        int idTienda = (idTiendaOverride > 0) ? idTiendaOverride : (conf ? conf->getIdTienda() : 1);

        QSqlQuery qDelAlbNube(dbNube);
        qDelAlbNube.prepare("DELETE FROM albaranes_nube WHERE id_tienda = ? AND id_local = ?");
        qDelAlbNube.bindValue(0, idTienda);
        qDelAlbNube.bindValue(1, idOriginal);
        qDelAlbNube.exec();

        if (nuevoIdFactura > 0) {
            QSqlQuery qInsFacNube(dbNube);
            qInsFacNube.prepare("INSERT INTO facturas_nube (id_tienda, id_local, nFactura, fechaFactura, idProveedor, "
                                "totalBase, totalIva, totalRe, total, vencimiento, pagada, notas) "
                                "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
                                "ON DUPLICATE KEY UPDATE nFactura=VALUES(nFactura), fechaFactura=VALUES(fechaFactura), "
                                "idProveedor=VALUES(idProveedor), totalBase=VALUES(totalBase), totalIva=VALUES(totalIva), "
                                "totalRe=VALUES(totalRe), total=VALUES(total), vencimiento=VALUES(vencimiento), "
                                "pagada=VALUES(pagada), notas=VALUES(notas)");
            qInsFacNube.bindValue(0, idTienda);
            qInsFacNube.bindValue(1, nuevoIdFactura);
            qInsFacNube.bindValue(2, nuevoNDoc);
            qInsFacNube.bindValue(3, fecha);
            qInsFacNube.bindValue(4, idProveedor);
            qInsFacNube.bindValue(5, totalBase);
            qInsFacNube.bindValue(6, totalIva);
            qInsFacNube.bindValue(7, totalRe);
            qInsFacNube.bindValue(8, total);
            qInsFacNube.bindValue(9, vencimiento);
            qInsFacNube.bindValue(10, pagada);
            qInsFacNube.bindValue(11, notas);
            qInsFacNube.exec();
        }

        QSqlQuery qPedNube(dbNube);
        qPedNube.prepare("UPDATE pedidos_nube SET npedido = ?, nFactura = ? "
                         "WHERE id_tienda = ? AND (npedido = ? OR nFactura = ?) AND idProveedor = ?");
        qPedNube.bindValue(0, nuevoNDoc);
        qPedNube.bindValue(1, nuevoNDoc);
        qPedNube.bindValue(2, idTienda);
        qPedNube.bindValue(3, nAlbaran);
        qPedNube.bindValue(4, nAlbaran);
        qPedNube.bindValue(5, idProveedor);
        qPedNube.exec();

        if (nuevoNDoc != nAlbaran) {
            QSqlQuery qLinNube(dbNube);
            qLinNube.prepare("UPDATE lineaspedido_nube SET nDocumento = ? "
                             "WHERE id_tienda = ? AND nDocumento = ? AND idProveedor = ?");
            qLinNube.bindValue(0, nuevoNDoc);
            qLinNube.bindValue(1, idTienda);
            qLinNube.bindValue(2, nAlbaran);
            qLinNube.bindValue(3, idProveedor);
            qLinNube.exec();
        }
    }

    // Registrar auditoría en logs
    insertarLog(base, "Modificación", conf->getUsuario(),
                QString("Conversión de Albarán %1 a Factura %2 para Proveedor ID %3")
                    .arg(nAlbaran, nuevoNDoc, idProveedor));

    return true;
}

/**
 * @brief Edita los datos de cabecera de una factura o albarán (número, fechas, importes, pagada y notas).
 */
bool baseDatos::editarDocumentoCompra(QString base, bool esFactura, int idLocal, const QString &nDocOriginal,
                                      const QString &idProveedor, const QString &nuevoNDoc, const QString &nuevaFecha,
                                      const QString &nuevoVencimiento, double totalBase, double totalIva,
                                      double totalRe, double total, int pagada, const QString &notas,
                                      int idTiendaOverride)
{
    QSqlDatabase db = QSqlDatabase::database(base);
    if (!db.isOpen()) {
        qDebug() << "editarDocumentoCompra: BD no abierta";
        return false;
    }

    QString tabla = esFactura ? "facturas" : "albaranes";

    // Verificar que no exista otro documento con el mismo número para el mismo proveedor
    if (nuevoNDoc != nDocOriginal) {
        QSqlQuery qCheck(db);
        qCheck.prepare(QString("SELECT COUNT(*) FROM %1 WHERE nFactura = ? AND idProveedor = ? AND id != ?").arg(tabla));
        qCheck.bindValue(0, nuevoNDoc);
        qCheck.bindValue(1, idProveedor);
        qCheck.bindValue(2, idLocal);
        if (qCheck.exec() && qCheck.next() && qCheck.value(0).toInt() > 0) {
            qDebug() << "editarDocumentoCompra: ya existe otro documento con número" << nuevoNDoc;
            return false;
        }
    }

    if (!db.transaction()) {
        qDebug() << "editarDocumentoCompra: error iniciando transacción:" << db.lastError().text();
        return false;
    }

    QSqlQuery qUpd(db);
    if (esFactura) {
        qUpd.prepare("UPDATE facturas SET nFactura = ?, fechaFactura = ?, vencimiento = ?, "
                     "totalBase = ?, totalIva = ?, totalRe = ?, total = ?, pagada = ?, notas = ? "
                     "WHERE id = ?");
        qUpd.bindValue(0, nuevoNDoc);
        qUpd.bindValue(1, nuevaFecha);
        qUpd.bindValue(2, nuevoVencimiento);
        qUpd.bindValue(3, totalBase);
        qUpd.bindValue(4, totalIva);
        qUpd.bindValue(5, totalRe);
        qUpd.bindValue(6, total);
        qUpd.bindValue(7, pagada);
        qUpd.bindValue(8, notas);
        qUpd.bindValue(9, idLocal);
    } else {
        qUpd.prepare("UPDATE albaranes SET nFactura = ?, fechaFactura = ?, "
                     "totalBase = ?, totalIva = ?, totalRe = ?, total = ?, notas = ? "
                     "WHERE id = ?");
        qUpd.bindValue(0, nuevoNDoc);
        qUpd.bindValue(1, nuevaFecha);
        qUpd.bindValue(2, totalBase);
        qUpd.bindValue(3, totalIva);
        qUpd.bindValue(4, totalRe);
        qUpd.bindValue(5, total);
        qUpd.bindValue(6, notas);
        qUpd.bindValue(7, idLocal);
    }
    if (!qUpd.exec()) {
        qDebug() << "editarDocumentoCompra: error actualizando" << tabla << ":" << qUpd.lastError().text();
        db.rollback();
        return false;
    }

    // Actualizar también los importes/fechas/número en pedidos relacionados
    QSqlQuery qPed(db);
    if (esFactura) {
        qPed.prepare("UPDATE pedidos SET npedido = ?, nFactura = ?, fechaPedido = ?, "
                     "totalbase = ?, totaliva = ?, totalre = ?, total = ?, notas = ? "
                     "WHERE (npedido = ? OR nFactura = ?) AND idProveedor = ?");
        qPed.bindValue(0, nuevoNDoc);
        qPed.bindValue(1, nuevoNDoc);
        qPed.bindValue(2, nuevaFecha);
        qPed.bindValue(3, totalBase);
        qPed.bindValue(4, totalIva);
        qPed.bindValue(5, totalRe);
        qPed.bindValue(6, total);
        qPed.bindValue(7, notas);
        qPed.bindValue(8, nDocOriginal);
        qPed.bindValue(9, nDocOriginal);
        qPed.bindValue(10, idProveedor);
    } else {
        qPed.prepare("UPDATE pedidos SET npedido = ?, fechaPedido = ?, "
                     "totalbase = ?, totaliva = ?, totalre = ?, total = ?, notas = ? "
                     "WHERE npedido = ? AND idProveedor = ?");
        qPed.bindValue(0, nuevoNDoc);
        qPed.bindValue(1, nuevaFecha);
        qPed.bindValue(2, totalBase);
        qPed.bindValue(3, totalIva);
        qPed.bindValue(4, totalRe);
        qPed.bindValue(5, total);
        qPed.bindValue(6, notas);
        qPed.bindValue(7, nDocOriginal);
        qPed.bindValue(8, idProveedor);
    }
    if (!qPed.exec()) {
        qDebug() << "editarDocumentoCompra: error actualizando pedidos:" << qPed.lastError().text();
        db.rollback();
        return false;
    }

    // Si cambió el número del documento, propagarlo a lineaspedido y albaranes agrupados
    if (nuevoNDoc != nDocOriginal) {
        QSqlQuery qLin(db);
        qLin.prepare("UPDATE lineaspedido SET nDocumento = ? WHERE nDocumento = ? AND idProveedor = ?");
        qLin.bindValue(0, nuevoNDoc);
        qLin.bindValue(1, nDocOriginal);
        qLin.bindValue(2, idProveedor);
        if (!qLin.exec()) {
            qDebug() << "editarDocumentoCompra: error actualizando lineaspedido:" << qLin.lastError().text();
            db.rollback();
            return false;
        }

        if (esFactura) {
            QSqlQuery qAlbAgrup(db);
            qAlbAgrup.prepare("UPDATE albaranes SET idFactura = ? WHERE idFactura = ? AND idProveedor = ?");
            qAlbAgrup.bindValue(0, nuevoNDoc);
            qAlbAgrup.bindValue(1, nDocOriginal);
            qAlbAgrup.bindValue(2, idProveedor);
            if (!qAlbAgrup.exec()) {
                qDebug() << "editarDocumentoCompra: error actualizando albaranes agrupados:" << qAlbAgrup.lastError().text();
                db.rollback();
                return false;
            }
        }
    }

    if (!db.commit()) {
        qDebug() << "editarDocumentoCompra: error en commit:" << db.lastError().text();
        db.rollback();
        return false;
    }

    // Propagar inmediatamente a la nube si está disponible
    if (QSqlDatabase::contains(SyncManager::CONEXION_NUBE) &&
        QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen()) {
        QSqlDatabase dbNube = QSqlDatabase::database(SyncManager::CONEXION_NUBE);
        int idTienda = (idTiendaOverride > 0) ? idTiendaOverride : (conf ? conf->getIdTienda() : 1);

        QSqlQuery qNube(dbNube);
        if (esFactura) {
            qNube.prepare("UPDATE facturas_nube SET nFactura = ?, fechaFactura = ?, vencimiento = ?, "
                          "totalBase = ?, totalIva = ?, totalRe = ?, total = ?, pagada = ?, notas = ? "
                          "WHERE id_tienda = ? AND id_local = ?");
            qNube.bindValue(0, nuevoNDoc);
            qNube.bindValue(1, nuevaFecha);
            qNube.bindValue(2, nuevoVencimiento);
            qNube.bindValue(3, totalBase);
            qNube.bindValue(4, totalIva);
            qNube.bindValue(5, totalRe);
            qNube.bindValue(6, total);
            qNube.bindValue(7, pagada);
            qNube.bindValue(8, notas);
            qNube.bindValue(9, idTienda);
            qNube.bindValue(10, idLocal);
        } else {
            qNube.prepare("UPDATE albaranes_nube SET nFactura = ?, fechaFactura = ?, "
                          "totalBase = ?, totalIva = ?, totalRe = ?, total = ?, notas = ? "
                          "WHERE id_tienda = ? AND id_local = ?");
            qNube.bindValue(0, nuevoNDoc);
            qNube.bindValue(1, nuevaFecha);
            qNube.bindValue(2, totalBase);
            qNube.bindValue(3, totalIva);
            qNube.bindValue(4, totalRe);
            qNube.bindValue(5, total);
            qNube.bindValue(6, notas);
            qNube.bindValue(7, idTienda);
            qNube.bindValue(8, idLocal);
        }
        qNube.exec();

        QSqlQuery qPedNube(dbNube);
        if (esFactura) {
            qPedNube.prepare("UPDATE pedidos_nube SET npedido = ?, nFactura = ?, fechaPedido = ?, "
                             "totalbase = ?, totaliva = ?, totalre = ?, total = ?, notas = ? "
                             "WHERE id_tienda = ? AND (npedido = ? OR nFactura = ?) AND idProveedor = ?");
            qPedNube.bindValue(0, nuevoNDoc);
            qPedNube.bindValue(1, nuevoNDoc);
            qPedNube.bindValue(2, nuevaFecha);
            qPedNube.bindValue(3, totalBase);
            qPedNube.bindValue(4, totalIva);
            qPedNube.bindValue(5, totalRe);
            qPedNube.bindValue(6, total);
            qPedNube.bindValue(7, notas);
            qPedNube.bindValue(8, idTienda);
            qPedNube.bindValue(9, nDocOriginal);
            qPedNube.bindValue(10, nDocOriginal);
            qPedNube.bindValue(11, idProveedor);
        } else {
            qPedNube.prepare("UPDATE pedidos_nube SET npedido = ?, fechaPedido = ?, "
                             "totalbase = ?, totaliva = ?, totalre = ?, total = ?, notas = ? "
                             "WHERE id_tienda = ? AND npedido = ? AND idProveedor = ?");
            qPedNube.bindValue(0, nuevoNDoc);
            qPedNube.bindValue(1, nuevaFecha);
            qPedNube.bindValue(2, totalBase);
            qPedNube.bindValue(3, totalIva);
            qPedNube.bindValue(4, totalRe);
            qPedNube.bindValue(5, total);
            qPedNube.bindValue(6, notas);
            qPedNube.bindValue(7, idTienda);
            qPedNube.bindValue(8, nDocOriginal);
            qPedNube.bindValue(9, idProveedor);
        }
        qPedNube.exec();

        if (nuevoNDoc != nDocOriginal) {
            QSqlQuery qLinNube(dbNube);
            qLinNube.prepare("UPDATE lineaspedido_nube SET nDocumento = ? "
                             "WHERE id_tienda = ? AND nDocumento = ? AND idProveedor = ?");
            qLinNube.bindValue(0, nuevoNDoc);
            qLinNube.bindValue(1, idTienda);
            qLinNube.bindValue(2, nDocOriginal);
            qLinNube.bindValue(3, idProveedor);
            qLinNube.exec();

            if (esFactura) {
                QSqlQuery qAlbAgrupNube(dbNube);
                qAlbAgrupNube.prepare("UPDATE albaranes_nube SET idFactura = ? "
                                      "WHERE id_tienda = ? AND idFactura = ? AND idProveedor = ?");
                qAlbAgrupNube.bindValue(0, nuevoNDoc);
                qAlbAgrupNube.bindValue(1, idTienda);
                qAlbAgrupNube.bindValue(2, nDocOriginal);
                qAlbAgrupNube.bindValue(3, idProveedor);
                qAlbAgrupNube.exec();
            }
        }
    }

    insertarLog(base, "Modificación", conf ? conf->getUsuario() : "",
                QString("Edición de %1 %2 -> %3 (Fecha: %4, Total: %5)")
                    .arg(esFactura ? "Factura" : "Albarán", nDocOriginal, nuevoNDoc, nuevaFecha,
                         QString::number(total, 'f', 2)));

    return true;
}

/**
 * @brief Reconcilia automáticamente cualquier albarán o factura que resida en 'pedidos'
 *        pero falte en las tablas 'albaranes' o 'facturas' debido a errores históricos o migraciones.
 * @param base Nombre de la conexión a la base de datos local.
 */
void baseDatos::reconciliarAlbaranesYFacturas(QString base) {
    QSqlDatabase db = QSqlDatabase::database(base);
    if (!db.isOpen()) return;

    QSqlQuery q(db);
    // 1. Reconciliar albaranes (pedidos con nFactura vacío o '0' que falten en albaranes)
    q.exec("INSERT INTO albaranes (nFactura, fechaFactura, idProveedor, totalBase, totalIva, totalRe, total, facturada, idFactura, notas) "
           "SELECT p.npedido, p.fechaPedido, p.idProveedor, p.totalbase, p.totaliva, p.totalre, p.total, "
           "CASE WHEN p.nFactura IS NOT NULL AND p.nFactura != '' AND p.nFactura != '0' THEN 1 ELSE 0 END, "
           "CASE WHEN p.nFactura IS NOT NULL AND p.nFactura != '' AND p.nFactura != '0' THEN p.nFactura ELSE '' END, "
           "p.notas "
           "FROM pedidos p "
           "WHERE (p.nFactura = '0' OR p.nFactura = '' OR p.nFactura IS NULL) "
           "AND NOT EXISTS ( "
           "    SELECT 1 FROM albaranes a WHERE a.nFactura = p.npedido AND a.idProveedor = p.idProveedor "
           ")");

    // 2. Reconciliar facturas (pedidos con nFactura válida que falten en facturas,
    //    agrupados por nFactura e idProveedor para no duplicar albaranes ya facturados)
    q.exec("INSERT INTO facturas (nFactura, fechaFactura, idProveedor, totalBase, totalIva, totalRe, total, vencimiento, pagada, notas) "
           "SELECT p.nFactura, MIN(p.fechaPedido), p.idProveedor, "
           "SUM(p.totalbase), SUM(p.totaliva), SUM(p.totalre), SUM(p.total), "
           "MIN(p.fechaPedido), 0, MAX(p.notas) "
           "FROM pedidos p "
           "WHERE p.nFactura IS NOT NULL AND p.nFactura != '' AND p.nFactura != '0' "
           "AND NOT EXISTS ( "
           "    SELECT 1 FROM facturas f WHERE f.nFactura = p.nFactura AND f.idProveedor = p.idProveedor "
           ") "
           "GROUP BY p.nFactura, p.idProveedor");
}

bool baseDatos::pasarLineaPedidoAHistorico(QString base, QStringList datos) {
  QSqlQuery consulta(QSqlDatabase::database(base));
  consulta.prepare(
      "INSERT INTO lineaspedido VALUES(NULL,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)");
  for (int i = 0; i < datos.length(); ++i) {
    consulta.bindValue(i, datos.at(i));
  }
  if (consulta.exec())
    return true;
  qDebug() << consulta.lastError().text();
  return false;
}

QSqlQuery baseDatos::ventas(QString fecha, QString tabla, QString base) {
  if (!esTablaTicketsValida(tabla)) {
    qWarning() << "ventas: tabla no permitida:" << tabla;
    return QSqlQuery();
  }
  QSqlQuery consulta(QSqlDatabase::database(base));
  consulta.prepare("SELECT sum(total) , fpago FROM `" + tabla +
                   "` WHERE fecha = ? group by fecha , fpago");
  consulta.bindValue(0, fecha);
  consulta.exec();
  return consulta;
}

QSqlQuery baseDatos::ventasPorUsusario(QString fecha, QString base) {
  QSqlQuery consulta(QSqlDatabase::database(base));
  consulta.prepare("SELECT sum(total) , usuario FROM tickets WHERE fecha = ? "
                   "group by fecha , usuario");
  consulta.bindValue(0, fecha);
  consulta.exec();
  return consulta;
}

QSqlQuery baseDatos::ventasDesdeUltimoArqueo(QString fechaI, QString horaI,
                                             QString tabla, QString base) {
  if (!esTablaTicketsValida(tabla)) {
    qWarning() << "ventasDesdeUltimoArqueo: tabla no permitida:" << tabla;
    return QSqlQuery();
  }
  QSqlQuery consulta(QSqlDatabase::database(base));
  consulta.prepare("SELECT sum(total) , fpago FROM `" + tabla +
                   "` WHERE concat_ws('/',fecha , hora) >= ? group by fpago");
  consulta.bindValue(0, fechaI + "/" + horaI);
  consulta.exec();
  return consulta;
}
QSqlQuery baseDatos::recuperarDatosUltimoArqueo(QString base) {
  QSqlQuery consulta(QSqlDatabase::database(base));
  consulta.exec("SELECT * FROM arqueos ORDER BY id DESC LIMIT 1");
  return consulta;
}

bool baseDatos::grabarArqueo(QStringList datos, QString base,
                             const QMap<double, int> &desglose) {
  QSqlDatabase db = QSqlDatabase::database(base);
  if (!db.isOpen() || !db.transaction()) {
    qDebug() << "grabarArqueo: no se pudo iniciar transacción:" << db.lastError().text();
    return false;
  }

  QSqlQuery consulta(db);
  consulta.prepare("INSERT INTO arqueos VALUES (NULL,?,?,?,?,?,?,?,?,?)");
  for (int i = 0; i < datos.length(); i++) {
    consulta.bindValue(i, datos.at(i));
  }
  if (!consulta.exec()) {
    qDebug() << consulta.lastError().text();
    db.rollback();
    return false;
  }

  // Guardar desglose de denominaciones si se proporcionó
  if (!desglose.isEmpty()) {
    int idArqueo = consulta.lastInsertId().toInt();
    QSqlQuery detalle(db);
    detalle.prepare(
        "INSERT INTO arqueos_detalle (idArqueo, denominacion, cantidad) "
        "VALUES (?, ?, ?)");
    QMapIterator<double, int> it(desglose);
    while (it.hasNext()) {
      it.next();
      if (it.value() > 0) {
        detalle.bindValue(0, idArqueo);
        detalle.bindValue(1, it.value() > 0 ? it.key() : 0);
        detalle.bindValue(2, it.value());
        if (!detalle.exec()) {
          qDebug() << "Error guardando detalle:" << detalle.lastError().text();
          db.rollback();
          return false;
        }
      }
    }
  }

  if (!db.commit()) {
    qDebug() << "grabarArqueo error en commit:" << db.lastError().text();
    db.rollback();
    return false;
  }
  return true;
}

/**
 * @brief Recupera el desglose de monedas y billetes para un arqueo específico.
 * @param idArqueo Identificador único del arqueo.
 * @param base Nombre de la conexión de base de datos.
 * @return QMap con las denominaciones como clave y las cantidades como valor.
 */
QMap<double, int> baseDatos::recuperarDesgloseArqueo(int idArqueo, QString base) {
  QMap<double, int> desglose;
  QSqlQuery consulta(QSqlDatabase::database(base));
  consulta.prepare("SELECT denominacion, cantidad FROM arqueos_detalle WHERE idArqueo = ?");
  consulta.bindValue(0, idArqueo);
  if (consulta.exec()) {
    while (consulta.next()) {
      desglose.insert(consulta.value(0).toDouble(), consulta.value(1).toInt());
    }
  } else {
    qDebug() << "Error recuperando desglose de arqueo:" << consulta.lastError().text();
  }
  return desglose;
}

/**
 * @brief Envía los datos completos del arqueo y su desglose a Google Sheets mediante Web App Apps Script.
 * @param datos Lista con los campos del arqueo (fecha, hora, vefectivo, vtarjeta, entradas, efectivo, descuadre, efectivoContado, usuario).
 * @param desglose Mapa de denominaciones y unidades contadas.
 * @param parent Objeto padre opcional para el NetworkAccessManager.
 * @return true si se inició la petición correctamente, false en caso contrario.
 */
bool baseDatos::enviarArqueoGoogleSheets(const QStringList &datos,
                                        const QMap<double, int> &desglose,
                                        QObject *parent) {
  // Leer configuración de Google Sheets desde tienda.ini global
  QString iniPathGlobal = Configuracion::rutaIniGlobal();
  QSettings settingsGlobal(iniPathGlobal, QSettings::IniFormat);
  settingsGlobal.beginGroup("GoogleSheets");
  bool habilitado = settingsGlobal.value("enviarGoogleSheets", false).toBool();
  QString urlStr = settingsGlobal.value("urlGoogleSheets", "").toString().trimmed();
  settingsGlobal.endGroup();

  if (!habilitado || urlStr.isEmpty()) {
    qDebug() << "Envío a Google Sheets no configurado o deshabilitado.";
    return false;
  }

  QUrl url(urlStr);
  if (!url.isValid()) {
    qWarning() << "La URL de Google Sheets no es válida:" << urlStr;
    return false;
  }

  // Obtener el nombre real de la tienda local (desde el archivo de conexión activo o la BD)
  QSettings settings(Configuracion::rutaIniConexion(), QSettings::IniFormat);
  // 1. Intentar desde tienda.ini [Local] nombreTienda
  settings.beginGroup("Local");
  QString nombreTienda = settings.value("nombreTienda", "").toString().trimmed();
  settings.endGroup();

  // 2. Si está vacío o es "DB", intentar desde tienda.ini [BaseDatos] nombreTienda
  if (nombreTienda.isEmpty() || nombreTienda.compare("DB", Qt::CaseInsensitive) == 0) {
    settings.beginGroup("BaseDatos");
    nombreTienda = settings.value("nombreTienda", "").toString().trimmed();
    settings.endGroup();
  }

  // 3. Si sigue vacío o es "DB", consultar la tabla 'tiendas' de la base de datos local
  if ((nombreTienda.isEmpty() || nombreTienda.compare("DB", Qt::CaseInsensitive) == 0) && conf) {
    QSqlQuery qTienda(QSqlDatabase::database(conf->getConexionLocal()));
    if (qTienda.exec("SELECT nombre FROM tiendas WHERE local = '1' OR local = 1 LIMIT 1") && qTienda.next()) {
      QString nBd = qTienda.value(0).toString().trimmed();
      if (!nBd.isEmpty()) {
        nombreTienda = nBd;
      }
    }
  }

  // 4. Si aún no se encuentra, consultar la tabla configTicket
  if ((nombreTienda.isEmpty() || nombreTienda.compare("DB", Qt::CaseInsensitive) == 0) && conf) {
    QSqlQuery qTicket(QSqlDatabase::database(conf->getConexionLocal()));
    if (qTicket.exec("SELECT nombre FROM configTicket LIMIT 1") && qTicket.next()) {
      QString nTicket = qTicket.value(0).toString().trimmed();
      if (!nTicket.isEmpty()) {
        nombreTienda = nTicket;
      }
    }
  }

  // 5. Si como último recurso sigue sin nombre o es "DB", usar el nombre del equipo
  if (nombreTienda.isEmpty() || nombreTienda.compare("DB", Qt::CaseInsensitive) == 0) {
    nombreTienda = QHostInfo::localHostName();
  }

  // 1. Construir el objeto JSON principal del arqueo con todos los alias comunes
  QJsonObject jsonArqueo;
  jsonArqueo["tienda"] = nombreTienda;

  if (datos.size() >= 9) {
    // Formato de fecha estándar "yyyy-MM-dd"
    jsonArqueo["fecha"] = datos.at(0);
    // Formato de hora "hh:mm:ss"
    jsonArqueo["hora"] = datos.at(1);

    // Ventas en efectivo
    double vEfectivo = datos.at(2).toDouble();
    jsonArqueo["vefectivo"] = vEfectivo;
    jsonArqueo["ventasEfectivo"] = vEfectivo;
    jsonArqueo["ventas_efectivo"] = vEfectivo;
    jsonArqueo["efectivoVentas"] = vEfectivo;

    // Ventas con tarjeta
    double vTarjeta = datos.at(3).toDouble();
    jsonArqueo["vtarjeta"] = vTarjeta;
    jsonArqueo["ventasTarjeta"] = vTarjeta;
    jsonArqueo["ventas_tarjeta"] = vTarjeta;
    jsonArqueo["tarjeta"] = vTarjeta;

    // Ventas totales
    double vTotales = vEfectivo + vTarjeta;
    jsonArqueo["ventasTotales"] = vTotales;
    jsonArqueo["totalVentas"] = vTotales;
    jsonArqueo["ventas"] = vTotales;

    // Entradas / Salidas (retiradas)
    double entrSal = datos.at(4).toDouble();
    jsonArqueo["entradas"] = entrSal;
    jsonArqueo["salidas"] = entrSal;
    jsonArqueo["entradasSalidas"] = entrSal;

    // Efectivo teórico en caja
    double efectTeorico = datos.at(5).toDouble();
    jsonArqueo["efectivo"] = efectTeorico;
    jsonArqueo["efectivoTeorico"] = efectTeorico;
    jsonArqueo["totalEfectivo"] = efectTeorico;

    // Descuadre
    double descuadre = datos.at(6).toDouble();
    jsonArqueo["descuadre"] = descuadre;

    // Efectivo real contado
    double efectContado = datos.at(7).toDouble();
    jsonArqueo["efectivoContado"] = efectContado;
    jsonArqueo["efectivoReal"] = efectContado;
    jsonArqueo["contado"] = efectContado;

    // Usuario que realizó el arqueo
    jsonArqueo["usuario"] = datos.at(8);
  }

  // 2. Construir objeto JSON con el desglose detallado de todas las monedas y billetes
  QJsonObject jsonDesglose;
  QJsonArray jsonDetalleArray;
  QList<double> todasDenominaciones = {
      500.0, 200.0, 100.0, 50.0, 20.0, 10.0, 5.0,
      2.0, 1.0, 0.50, 0.20, 0.10, 0.05, 0.02, 0.01
  };

  for (double denom : todasDenominaciones) {
    int cantidad = desglose.value(denom, 0);
    QString clave = QString::number(denom, 'f', 2);
    jsonDesglose[clave] = cantidad;

    // Claves planas para facilitar la correspondencia con columnas individuales en Google Sheets
    QString clavePlana;
    if (denom >= 5.0) {
      clavePlana = QString("b%1").arg(static_cast<int>(denom));
    } else if (denom >= 1.0) {
      clavePlana = QString("m%1").arg(static_cast<int>(denom));
    } else {
      clavePlana = QString("m0_%1").arg(static_cast<int>(denom * 100), 2, 10, QChar('0'));
    }
    jsonArqueo[clavePlana] = cantidad;

    if (cantidad > 0) {
      QJsonObject item;
      item["denominacion"] = denom;
      item["cantidad"] = cantidad;
      item["total"] = denom * cantidad;
      jsonDetalleArray.append(item);
    }
  }
  jsonArqueo["desglose"] = jsonDesglose;
  jsonArqueo["detalle"] = jsonDetalleArray;

  // 3. Preparar la petición HTTP POST
  QNetworkRequest request(url);
  request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
  request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                       QNetworkRequest::NoLessSafeRedirectPolicy);

  // 4. Iniciar envío asíncrono
  qDebug().noquote() << "JSON enviado a Google Sheets:" << QJsonDocument(jsonArqueo).toJson(QJsonDocument::Compact);
  QNetworkAccessManager *manager = new QNetworkAccessManager(parent);
  QNetworkReply *reply = manager->post(
      request, QJsonDocument(jsonArqueo).toJson(QJsonDocument::Compact));

  QObject::connect(reply, &QNetworkReply::finished, [reply, manager]() {
    if (reply->error() == QNetworkReply::NoError) {
      qDebug() << "Arqueo registrado exitosamente en Google Sheets.";
    } else {
      qWarning() << "Error al enviar el arqueo a Google Sheets:"
                 << reply->errorString();
    }
    reply->deleteLater();
    manager->deleteLater();
  });

  return true;
}

/**
 * @brief Recupera un arqueo por su ID de BD y lo envía a Google Sheets con su desglose.
 * @param idArqueo Identificador del arqueo.
 * @param base Nombre de la conexión de base de datos.
 * @param parent Objeto padre opcional.
 * @return true si se inició el envío correctamente, false si no se encontró o hubo error.
 */
bool baseDatos::enviarArqueoPorIdGoogleSheets(int idArqueo, QString base, QObject *parent) {
  QSqlQuery consulta(QSqlDatabase::database(base));
  consulta.prepare("SELECT DATE_FORMAT(fecha, '%Y-%m-%d'), hora, ventasEfectivo, ventasTarjeta, "
                   "entradas, efectivoReal, descuadre, efectivoContado, usuario FROM arqueos WHERE id = ?");
  consulta.bindValue(0, idArqueo);
  if (consulta.exec() && consulta.next()) {
    QStringList datos;
    datos << consulta.value(0).toString()
          << consulta.value(1).toString()
          << QString::number(consulta.value(2).toDouble(), 'f', 2)
          << QString::number(consulta.value(3).toDouble(), 'f', 2)
          << QString::number(consulta.value(4).toDouble(), 'f', 2)
          << QString::number(consulta.value(5).toDouble(), 'f', 2)
          << QString::number(consulta.value(6).toDouble(), 'f', 2)
          << QString::number(consulta.value(7).toDouble(), 'f', 2)
          << consulta.value(8).toString();
    QMap<double, int> desglose = recuperarDesgloseArqueo(idArqueo, base);
    return enviarArqueoGoogleSheets(datos, desglose, parent);
  }
  return false;
}

QSqlQuery baseDatos::ventasEntreFechas(QString fechaI, QString FechaF,
                                       QString tabla, QString base) {
  if (!esTablaTicketsValida(tabla)) {
    qWarning() << "ventasEntreFechas: tabla no permitida:" << tabla;
    return QSqlQuery();
  }
  // Se usa DATE_FORMAT para que la fecha llegue como VARCHAR "yyyy-MM-dd" al driver
  // Qt 6.11 + MariaDB 12.x. Sin el format, el driver devuelve QDate y toString()
  // sin formato usa el locale del sistema (vacío o "dd/MM/yyyy" en español).
  QSqlQuery consulta(QSqlDatabase::database(base));
  consulta.prepare("SELECT DATE_FORMAT(fecha,'%Y-%m-%d') , SUM(total) FROM `" +
                   tabla + "` WHERE fecha >= ? AND fecha <= ? GROUP BY fecha");
  consulta.bindValue(0, fechaI);
  consulta.bindValue(1, FechaF);
  consulta.exec();
  return consulta;
}

int baseDatos::nTarjetasDesdeUltimoArqueo(QString fechaI, QString horaI,
                                          QString base) {
  QSqlQuery consulta(QSqlDatabase::database(base));
  consulta.prepare("SELECT count(*) FROM tickets t JOIN fpago f ON t.fpago = f.id WHERE ((t.fecha > ?) OR (t.fecha "
                   "= ? AND t.hora >= ?)) AND f.efectivo = 0");
  consulta.bindValue(0, fechaI);
  consulta.bindValue(1, fechaI);
  consulta.bindValue(2, horaI);
  consulta.exec();
  consulta.first();
  return consulta.value(0).toInt();
}

/**
 * @brief Suma el total de anticipos en encargos abonados mediante medios NO efectivo desde el último arqueo.
 */
double baseDatos::anticiposNoEfectivoDesdeUltimoArqueo(QString fechaI, QString horaI, QString base) {
  QString fechaHoraUltimoArqueo = fechaI + " " + horaI;
  QSqlQuery consultaIngresos(QSqlDatabase::database(base));
  
  // 1. Suma de ingresos por anticipos en tarjeta / no-efectivo registrados desde el último arqueo
  consultaIngresos.prepare(
      "SELECT SUM(e.anticipo) "
      "FROM encargos e "
      "LEFT JOIN fpago f ON (e.forma_pago = f.tipo OR e.forma_pago = CAST(f.id AS CHAR)) "
      "WHERE e.fecha_encargo >= ? AND e.anticipo > 0 AND (f.efectivo = 0 OR (f.efectivo IS NULL AND LOWER(e.forma_pago) NOT LIKE '%efectivo%' AND LOWER(e.forma_pago) NOT LIKE '%contado%'))"
  );
  consultaIngresos.bindValue(0, fechaHoraUltimoArqueo);

  double ingresos = 0.0;
  if (consultaIngresos.exec() && consultaIngresos.first()) {
    ingresos = consultaIngresos.value(0).toDouble();
  }

  // 2. Suma de devoluciones de anticipos mediante tarjeta / no-efectivo realizadas desde el último arqueo
  QSqlQuery consultaDevoluciones(QSqlDatabase::database(base));
  consultaDevoluciones.prepare(
      "SELECT SUM(e.dev_anticipo) "
      "FROM encargos e "
      "LEFT JOIN fpago f ON (e.dev_forma_pago = f.tipo OR e.dev_forma_pago = CAST(f.id AS CHAR)) "
      "WHERE e.dev_fecha >= ? AND e.dev_anticipo > 0 AND (f.efectivo = 0 OR (f.efectivo IS NULL AND LOWER(e.dev_forma_pago) NOT LIKE '%efectivo%' AND LOWER(e.dev_forma_pago) NOT LIKE '%contado%'))"
  );
  consultaDevoluciones.bindValue(0, fechaHoraUltimoArqueo);

  double devoluciones = 0.0;
  if (consultaDevoluciones.exec() && consultaDevoluciones.first()) {
    devoluciones = consultaDevoluciones.value(0).toDouble();
  }

  // Retornar el importe neto de anticipos en tarjeta
  return ingresos - devoluciones;
}

/**
 * @brief Devuelve la cantidad de operaciones netas de anticipo en encargos por medios NO efectivo desde el último arqueo.
 */
int baseDatos::nAnticiposNoEfectivoDesdeUltimoArqueo(QString fechaI, QString horaI, QString base) {
  QString fechaHoraUltimoArqueo = fechaI + " " + horaI;

  QSqlQuery consultaIngresos(QSqlDatabase::database(base));
  consultaIngresos.prepare(
      "SELECT COUNT(*) "
      "FROM encargos e "
      "LEFT JOIN fpago f ON (e.forma_pago = f.tipo OR e.forma_pago = CAST(f.id AS CHAR)) "
      "WHERE e.fecha_encargo >= ? AND e.anticipo > 0 AND (f.efectivo = 0 OR (f.efectivo IS NULL AND LOWER(e.forma_pago) NOT LIKE '%efectivo%' AND LOWER(e.forma_pago) NOT LIKE '%contado%'))"
  );
  consultaIngresos.bindValue(0, fechaHoraUltimoArqueo);
  
  int nIngresos = 0;
  if (consultaIngresos.exec() && consultaIngresos.first()) {
    nIngresos = consultaIngresos.value(0).toInt();
  }

  QSqlQuery consultaDevoluciones(QSqlDatabase::database(base));
  consultaDevoluciones.prepare(
      "SELECT COUNT(*) "
      "FROM encargos e "
      "LEFT JOIN fpago f ON (e.dev_forma_pago = f.tipo OR e.dev_forma_pago = CAST(f.id AS CHAR)) "
      "WHERE e.dev_fecha >= ? AND e.dev_anticipo > 0 AND (f.efectivo = 0 OR (f.efectivo IS NULL AND LOWER(e.dev_forma_pago) NOT LIKE '%efectivo%' AND LOWER(e.dev_forma_pago) NOT LIKE '%contado%'))"
  );
  consultaDevoluciones.bindValue(0, fechaHoraUltimoArqueo);

  int nDevoluciones = 0;
  if (consultaDevoluciones.exec() && consultaDevoluciones.first()) {
    nDevoluciones = consultaDevoluciones.value(0).toInt();
  }

  return nIngresos - nDevoluciones;
}

/**
 * @brief Suma el total neto de anticipos en encargos abonados o devueltos en EFECTIVO desde el último arqueo.
 */
double baseDatos::anticiposEfectivoDesdeUltimoArqueo(QString fechaI, QString horaI, QString base) {
  QString fechaHoraUltimoArqueo = fechaI + " " + horaI;
  QSqlQuery consultaIngresos(QSqlDatabase::database(base));

  // 1. Suma de ingresos por anticipos en efectivo registrados desde el último arqueo
  consultaIngresos.prepare(
      "SELECT SUM(e.anticipo) "
      "FROM encargos e "
      "LEFT JOIN fpago f ON (e.forma_pago = f.tipo OR e.forma_pago = CAST(f.id AS CHAR)) "
      "WHERE e.fecha_encargo >= ? AND e.anticipo > 0 AND "
      "(f.efectivo = 1 OR (f.efectivo IS NULL AND (LOWER(e.forma_pago) LIKE '%efectivo%' OR LOWER(e.forma_pago) LIKE '%contado%' OR TRIM(COALESCE(e.forma_pago, '')) = '')))"
  );
  consultaIngresos.bindValue(0, fechaHoraUltimoArqueo);

  double ingresos = 0.0;
  if (consultaIngresos.exec() && consultaIngresos.first()) {
    ingresos = consultaIngresos.value(0).toDouble();
  }

  // 2. Suma de devoluciones de anticipos mediante efectivo realizadas desde el último arqueo
  QSqlQuery consultaDevoluciones(QSqlDatabase::database(base));
  consultaDevoluciones.prepare(
      "SELECT SUM(e.dev_anticipo) "
      "FROM encargos e "
      "LEFT JOIN fpago f ON (e.dev_forma_pago = f.tipo OR e.dev_forma_pago = CAST(f.id AS CHAR)) "
      "WHERE e.dev_fecha >= ? AND e.dev_anticipo > 0 AND "
      "(f.efectivo = 1 OR (f.efectivo IS NULL AND (LOWER(e.dev_forma_pago) LIKE '%efectivo%' OR LOWER(e.dev_forma_pago) LIKE '%contado%' OR TRIM(COALESCE(e.dev_forma_pago, '')) = '')))"
  );
  consultaDevoluciones.bindValue(0, fechaHoraUltimoArqueo);

  double devoluciones = 0.0;
  if (consultaDevoluciones.exec() && consultaDevoluciones.first()) {
    devoluciones = consultaDevoluciones.value(0).toDouble();
  }

  return ingresos - devoluciones;
}

QSqlQuery baseDatos::devolverTablaCompleta(QString base, QString nombreTabla) {
  // SEC: solo se permite consultar tablas de la whitelist (identificadores fijos)
  static const QRegularExpression reId("^[A-Za-z_][A-Za-z0-9_]*$");
  if (!reId.match(nombreTabla).hasMatch()) {
    qWarning() << "devolverTablaCompleta: identificador no válido:" << nombreTabla;
    return QSqlQuery();
  }
  const QString conn = base.isEmpty() ? conf->getConexionLocal() : base;
  QSqlQuery consulta(QSqlDatabase::database(conn));
  consulta.exec("SELECT * FROM `" + nombreTabla + "`");
  return consulta;
}

QSqlQuery baseDatos::ejecutarSentencia(QString sentencia, QString base) {
  QSqlQuery consulta(QSqlDatabase::database(base));
  consulta.exec(sentencia);
  qDebug() << consulta.lastError();
  return consulta;
}

QSqlQuery baseDatos::ejecutarSentencia(QString sentencia, QSqlDatabase db) {
  QSqlQuery consulta(db);
  consulta.exec(sentencia);
  qDebug() << consulta.lastError();
  return consulta;
}

QSqlQuery baseDatos::recuperarPedidos(QString base) {
  QSqlQuery consulta(QSqlDatabase::database(base));
  consulta.exec("SELECT * FROM albaranes_tmp");
  if (!consulta.isValid()) {
    qDebug() << consulta.lastError().text();
  }
  return consulta;
}
double baseDatos::ESdesdeFecha(QString fecha, QString hora, QString base) {
  QSqlQuery consulta(QSqlDatabase::database(base));
  consulta.prepare("SELECT sum(cantidad) FROM entradasSalidas WHERE "
                   "concat_ws('/',fecha,hora) >= ?");
  consulta.bindValue(0, fecha + "/" + hora);
  consulta.exec();
  consulta.first();
  return consulta.value(0).toDouble();
}

QString baseDatos::idLote(QString base, QString cod, QString lote,
                          QString fecha) {
  QSqlQuery consulta(QSqlDatabase::database(base));
  consulta.prepare("SELECT id FROM lotes WHERE ean = :id_producto AND lote = "
                   ":lote AND fecha = :fecha");
  consulta.bindValue(":id_producto", cod);
  consulta.bindValue(":lote", lote);
  consulta.bindValue(":fecha", fecha);
  if (consulta.exec() && consulta.first()) {
    return consulta.value(0).toString();
  }
  return "0";
}

int baseDatos::unidadesLote(QString base, QString idLote) {
  if (idLote.isEmpty())
    return 0;

  QSqlQuery consulta(QSqlDatabase::database(base));
  consulta.prepare("SELECT cantidad FROM lotes WHERE id = :id_lote");
  consulta.bindValue(":id_lote", idLote);
  if (consulta.exec() && consulta.first()) {
    return consulta.value(0).toInt();
  }
  return 0;
}

bool baseDatos::borrarLotesArticulo(QString nombreConexion, QString codigo) {
  QSqlQuery consulta(QSqlDatabase::database(nombreConexion));
  consulta.prepare("DELETE FROM lotes WHERE ean = ?");
  consulta.bindValue(0, codigo);
  if (consulta.exec()) {
    return true;
  }
  qDebug() << consulta.lastError();
  return false;
}

void baseDatos::aumentarLote(QString base, QString idLote, int uds) {
  QSqlQuery consulta(QSqlDatabase::database(base));

  consulta.prepare("UPDATE lotes SET cantidad = cantidad + ? WHERE id = ?");
  consulta.bindValue(0, uds);
  consulta.bindValue(1, idLote);
  consulta.exec();
  if (consulta.numRowsAffected() == 1) {
    qDebug() << "Aumentar lote";

  } else {
    qDebug() << consulta.lastError();
  }
}

void baseDatos::disminuirLote(QString cod, QString fecha, int uds) {
  if (uds <= 0) {
    return;
  }

  QSqlDatabase db = QSqlDatabase::database(conf->getConexionLocal());
  QSqlQuery consulta(db);

  // Buscar primero un lote con existencias positivas en la fecha solicitada
  consulta.prepare("SELECT id, cantidad FROM lotes WHERE ean = ? "
                   "AND fecha = ? AND cantidad > 0 ORDER BY id ASC");
  consulta.bindValue(0, cod);
  consulta.bindValue(1, fecha);
  if (!consulta.exec()) {
    qDebug() << consulta.lastError().text();
    return;
  }

  if (!consulta.first()) {
    // La fecha a descontar no tiene lotes positivos para este producto.
    // Consultar las fechas registradas con existencias positivas (FIFO).
    QSqlQuery qFechas(db);
    qFechas.prepare("SELECT DATE_FORMAT(fecha, '%Y-%m-%d') AS f, sum(cantidad) AS cant "
                    "FROM lotes WHERE ean = ? AND cantidad > 0 GROUP BY fecha HAVING cant > 0 ORDER BY f ASC");
    qFechas.bindValue(0, cod);
    QStringList opciones;
    if (qFechas.exec()) {
      while (qFechas.next()) {
        opciones << QString("%1 (Stock: %2)").arg(qFechas.value("f").toString()).arg(qFechas.value("cant").toString());
      }
    }

    if (!opciones.isEmpty()) {
      QString fechaElegida;
      if (QApplication::activeWindow()) {
        bool ok = false;
        QString selec = QInputDialog::getItem(
            QApplication::activeWindow(),
            "Seleccionar fecha a descontar",
            "La fecha indicada no coincide con ningún lote con existencias para este producto.\n"
            "Seleccione la fecha de la que desea descontar:",
            opciones, 0, false, &ok);
        if (ok && !selec.isEmpty()) {
          fechaElegida = selec.split(" ").first();
        }
      }
      // Si no hay ventana activa o se canceló el diálogo pero existen lotes positivos,
      // descontar del lote más antiguo (FIFO) para no coexistir stock positivo y negativo.
      if (fechaElegida.isEmpty()) {
        fechaElegida = opciones.first().split(" ").first();
      }
      disminuirLote(cod, fechaElegida, uds);
      return;
    }

    // No queda ningún lote positivo en ninguna fecha: acumular el déficit en "2000-01-01"
    qDebug() << "Sin lotes positivos, acumulando stock negativo en 2000-01-01 para artículo:" << cod;
    QSqlQuery qNeg(db);
    qNeg.prepare("SELECT id FROM lotes WHERE ean = ? AND fecha = '2000-01-01' LIMIT 1");
    qNeg.bindValue(0, cod);
    if (qNeg.exec() && qNeg.next()) {
      QString idLoteNeg = qNeg.value(0).toString();
      QSqlQuery qUp(db);
      qUp.prepare("UPDATE lotes SET cantidad = cantidad - ? WHERE id = ?");
      qUp.bindValue(0, uds);
      qUp.bindValue(1, idLoteNeg);
      if (!qUp.exec()) {
        qDebug() << qUp.lastError().text();
      }
    } else {
      consulta.prepare("INSERT INTO lotes (ean, lote, fecha, cantidad) "
                       "VALUES (?, '', '2000-01-01', ?)");
      consulta.bindValue(0, cod);
      consulta.bindValue(1, -uds);
      if (!consulta.exec()) {
        qDebug() << consulta.lastError() << "Sin lotes";
      }
    }
    return;
  }

  QString id = consulta.record().value(0).toString();
  qDebug() << id;
  int cantActual = consulta.record().value(1).toInt();
  if (cantActual <= uds) {
    int resto = uds - cantActual;
    consulta.prepare("DELETE FROM lotes WHERE id = ?");
    consulta.bindValue(0, id);
    if (!consulta.exec()) {
      qDebug() << consulta.lastError() << "borrando lote agotado";
      return;
    }

    if (resto > 0) {
      disminuirLote(cod, fecha, resto);
    }
    return;
  }
  int resto = cantActual - uds;
  if (resto <= 0) {
    // Si la cantidad resultante es 0 o menor, eliminar el lote para no dejar rastro
    consulta.prepare("DELETE FROM lotes WHERE id = ?");
    consulta.bindValue(0, id);
    if (!consulta.exec()) {
      qDebug() << consulta.lastError().text();
    }
  } else {
    consulta.prepare("UPDATE lotes SET cantidad = ? WHERE id = ?");
    consulta.bindValue(0, resto);
    consulta.bindValue(1, id);
    if (!consulta.exec()) {
      qDebug() << consulta.lastError().text();
    }
  }
  return;
}

void baseDatos::crearLote(QString base, QString ean, QString lote,
                          QString fecha, QString uds) {
  double cantidadNueva = uds.toDouble();
  if (qFuzzyIsNull(cantidadNueva)) {
    return;
  }
  QString fechaLimpia = fecha.trimmed().isEmpty() ? "2000-01-01" : fecha.trimmed();
  QString loteLimpio = lote.trimmed();

  QSqlDatabase db = QSqlDatabase::database(base);
  QSqlQuery qExist(db);
  // Unificar al insertar si ya existe un lote con el mismo (ean, lote, fecha)
  qExist.prepare("SELECT id, cantidad FROM lotes WHERE ean = ? AND COALESCE(lote, '') = ? AND fecha = ? ORDER BY id ASC LIMIT 1");
  qExist.bindValue(0, ean);
  qExist.bindValue(1, loteLimpio);
  qExist.bindValue(2, fechaLimpia);
  if (qExist.exec() && qExist.next()) {
    int idExist = qExist.value(0).toInt();
    double cantTotal = qExist.value(1).toDouble() + cantidadNueva;
    QSqlQuery qUp(db);
    if (qFuzzyIsNull(cantTotal)) {
      qUp.prepare("DELETE FROM lotes WHERE id = ?");
      qUp.bindValue(0, idExist);
    } else {
      qUp.prepare("UPDATE lotes SET cantidad = ? WHERE id = ?");
      qUp.bindValue(0, cantTotal);
      qUp.bindValue(1, idExist);
    }
    qUp.exec();
    return;
  }

  QSqlQuery consulta(db);
  consulta.prepare("INSERT INTO lotes VALUES (NULL,?,?,?,?)");
  consulta.bindValue(0, ean);
  consulta.bindValue(1, loteLimpio);
  consulta.bindValue(2, fechaLimpia);
  consulta.bindValue(3, cantidadNueva);
  if (!consulta.exec()) {
    qDebug() << consulta.lastError().text();
  }
}

int baseDatos::compensarStockNegativo(QString base, QString cod, int udsPositivas) {
  if (udsPositivas <= 0) {
    return udsPositivas;
  }

  int udsRestantes = udsPositivas;
  QSqlDatabase db = QSqlDatabase::database(base);
  QSqlQuery qNeg(db);

  // Buscar todos los lotes negativos del artículo ordenados por fecha (primero "2000-01-01" y luego cualquier otra fecha)
  qNeg.prepare("SELECT id, cantidad FROM lotes WHERE ean = ? AND cantidad < 0 ORDER BY fecha ASC, id ASC");
  qNeg.bindValue(0, cod);

  if (qNeg.exec()) {
    while (qNeg.next() && udsRestantes > 0) {
      QString idLoteNeg = qNeg.value("id").toString();
      int pendientes = qNeg.value("cantidad").toInt(); // Valor negativo
      int absPendientes = qAbs(pendientes);

      if (absPendientes > udsRestantes) {
        // La entrada cubre parcialmente el lote negativo
        QSqlQuery qUp(db);
        qUp.prepare("UPDATE lotes SET cantidad = cantidad + ? WHERE id = ?");
        qUp.bindValue(0, udsRestantes);
        qUp.bindValue(1, idLoteNeg);
        if (!qUp.exec()) {
          qDebug() << qUp.lastError().text();
          break;
        }
        udsRestantes = 0;
      } else {
        // La entrada cubre totalmente este lote negativo: se elimina y se sigue con el resto
        QSqlQuery qDel(db);
        qDel.prepare("DELETE FROM lotes WHERE id = ?");
        qDel.bindValue(0, idLoteNeg);
        if (!qDel.exec()) {
          qDebug() << qDel.lastError().text();
          break;
        }
        udsRestantes -= absPendientes;
      }
    }
  }

  return udsRestantes;
}

QSqlQuery baseDatos::lotesProducto(QString cod, QString nombreConnexion) {
  // Devuelve los lotes reales de un producto agrupando únicamente cuando coinciden
  // tanto el código de lote como la fecha de caducidad (sin ocultar lotes distintos con igual fecha).
  // Usamos DATE_FORMAT para que la fecha llegue como QString "yyyy-MM-dd".
  QSqlQuery consulta(QSqlDatabase::database(nombreConnexion));
  consulta.prepare("SELECT MIN(id) AS id, ean, COALESCE(lote, '') AS lote, "
                   "DATE_FORMAT(fecha,'%Y-%m-%d') AS fecha, SUM(cantidad) AS cantidad "
                   "FROM lotes WHERE ean = ? AND cantidad != 0 "
                   "GROUP BY ean, COALESCE(lote, ''), fecha "
                   "HAVING SUM(cantidad) != 0 ORDER BY fecha ASC, id ASC");
  consulta.bindValue(0, cod);
  if (!consulta.exec()) {
    qDebug() << consulta.lastError();
    return consulta;
  }
  return consulta;
}

QString baseDatos::sumarStockArticulo(QString id, QString nombreConnexion) {
  QSqlQuery consulta(QSqlDatabase::database(nombreConnexion));
  consulta.prepare("SELECT sum(cantidad) FROM lotes WHERE ean = ?");
  consulta.bindValue(0, id);
  if (consulta.exec() && consulta.first()) {
    return consulta.value(0).toString();
  }
  return "Desconocido";
}

QString baseDatos::ticketCercanoFecha(QString tabla, QString fecha,
                                      QString cuando) {
  // SEC: solo se permite consultar las tablas oficiales de tickets (whitelist)
  static const QStringList tablasPermitidas = {"tickets", "ticketss"};
  if (!tablasPermitidas.contains(tabla)) {
    qWarning() << "ticketCercanoFecha: tabla no permitida:" << tabla;
    return QString();
  }

  QSqlQuery consulta(QSqlDatabase::database(conf->getConexionLocal()));
  if (cuando == "minimo") {
    consulta.prepare("SELECT min(ticket) FROM " + tabla +
                     " WHERE concat_ws('/',fecha,hora) >= ?");
  } else {
    consulta.prepare("SELECT max(ticket) FROM " + tabla +
                     " WHERE concat_ws('/',fecha,hora) <= ?");
  }
  consulta.bindValue(0, fecha);
  if (consulta.exec() && consulta.first()) {
    return consulta.value(0).toString();
  }
  qDebug() << consulta.lastError();
  return QString();
}

QSqlQuery baseDatos::estadisticasVentaProductos(QString nPrimerTicket,
                                                QString nUltimoTicket,
                                                QString nPrimerTicketB,
                                                QString nUltimoTicketB) {
  QSqlQuery consulta(QSqlDatabase::database(conf->getConexionLocal()));
  consulta.prepare(
      "SELECT descripcion , sum(cantidad) FROM lineasticket WHERE "
      "cast(nticket as unsigned) between ? and ? "
      "or nticket between ? and ? group by cod order by descripcion asc");
  consulta.bindValue(0, nPrimerTicket);
  consulta.bindValue(1, nUltimoTicket);
  consulta.bindValue(2, nPrimerTicketB);
  consulta.bindValue(3, nUltimoTicketB);
  if (consulta.exec()) {
    consulta.first();
  } else {
    qDebug() << consulta.lastError();
  }
  return consulta;
}

QSqlQuery baseDatos::listadoVentaArticulos(QString inicio, QString final,
                                           QString nombreDB) {
  QSqlQuery consulta(QSqlDatabase::database(nombreDB));
  consulta.prepare("SELECT cod AS Código, descripcion AS Producto, SUM(cantidad) AS Cantidad "
                   "FROM lineasticket WHERE "
                   "concat_ws('/',fecha,hora) >= ? "
                   "AND concat_ws('/',fecha,hora) <= ? GROUP BY cod ORDER BY cod ASC");
  consulta.bindValue(0, inicio);
  consulta.bindValue(1, final);
  consulta.exec();
  // consulta.first();
  qDebug() << consulta.lastError();
  return consulta;
}

QSqlQuery baseDatos::listadoMovimientosEfectivo(QString db, QString inicio,
                                                QString final, int idTipo) {
  QSqlQuery consulta(QSqlDatabase::database(db));
  QString sql =
      // DATE_FORMAT: evita que Qt 6.11 devuelva QDate con toString() vacío en locale español
      "SELECT DATE_FORMAT(fecha,'%Y-%m-%d') AS fecha , hora , cantidad , motivosEntrada.descripcion , "
      "entradasSalidas.descripcion "
      "FROM entradasSalidas left join motivosEntrada on "
      "entradasSalidas.idTiposRentrada = "
      "motivosEntrada.idtiposEntrada WHERE fecha >= :inicio AND fecha <= :final";

  if (idTipo != -1) {
    sql += " AND idTiposRentrada = :idTipo";
  }

  consulta.prepare(sql);
  consulta.bindValue(":inicio", inicio);
  consulta.bindValue(":final", final);
  if (idTipo != -1) {
    consulta.bindValue(":idTipo", idTipo);
  }
  consulta.exec();
  // consulta.first();
  qDebug() << consulta.lastError();
  return consulta;
}

QSqlQuery baseDatos::listadoCaducados(QString base, QString desde,
                                      QString hasta) {
  QSqlQuery consulta(QSqlDatabase::database(base));
  // Unimos con artículos para obtener descripción y PVP. 
  // Filtramos por el motivo 'Cadicidad' para mantener la coherencia con los informes anteriores.
  consulta.prepare("SELECT h.id, h.ean, ABS(h.stock_new - h.stock_ant), a.descripcion, "
                   "DATE(h.fecha_hora), a.pvp, h.fecha_caducidad_new "
                   "FROM historico_stock h "
                   "JOIN articulos a ON h.ean = a.cod "
                   "WHERE (h.motivo = 'Cadicidad' OR h.motivo = 'Caducidad') "
                   "AND DATE(h.fecha_hora) >= ? AND DATE(h.fecha_hora) <= ? "
                   "ORDER BY h.fecha_hora DESC");
  consulta.bindValue(0, desde);
  consulta.bindValue(1, hasta);
  if (!consulta.exec())
    qDebug() << consulta.lastError();
  return consulta;
}

QMap<QString, QVariant> baseDatos::leerConfiguracion() {
  QMap<QString, QVariant> config;
  QSqlQuery consulta(QSqlDatabase::database(conf->getConexionLocal()));
  if (consulta.exec("SELECT * FROM configuracion") && consulta.first()) {
    config["recargoeq"] = consulta.value("recargoeq");
    config["precios_locales"] = consulta.value("precios_locales");
    config["vendedor_f1"] = consulta.value("vendedor_f1");
    config["vendedor_f2"] = consulta.value("vendedor_f2");
    config["vendedor_f3"] = consulta.value("vendedor_f3");
    config["vendedor_f4"] = consulta.value("vendedor_f4");
  }
  return config;
}

bool baseDatos::GuardarConfiguracion(QMap<QString, QVariant> datos) {
  QSqlQuery consulta(QSqlDatabase::database(conf->getConexionLocal()));
  
  // Comprobar si ya existe algún registro en la tabla de configuración
  bool existeRegistro = false;
  if (consulta.exec("SELECT COUNT(*) FROM configuracion") && consulta.next()) {
    existeRegistro = (consulta.value(0).toInt() > 0);
  }

  if (existeRegistro) {
    // Si ya existe registro, actualizamos la fila existente
    consulta.prepare("UPDATE configuracion SET recargoeq = ?, precios_locales = ?, "
                     "vendedor_f1 = ?, vendedor_f2 = ?, vendedor_f3 = ?, vendedor_f4 = ?");
    consulta.bindValue(0, datos.value("recargoeq", 0));
    consulta.bindValue(1, datos.value("precios_locales", 0));
    consulta.bindValue(2, datos.value("vendedor_f1"));
    consulta.bindValue(3, datos.value("vendedor_f2"));
    consulta.bindValue(4, datos.value("vendedor_f3"));
    consulta.bindValue(5, datos.value("vendedor_f4"));
    if (!consulta.exec()) {
      qDebug() << "Error al actualizar configuración:" << consulta.lastError().text();
      return false;
    }
    return true;
  } else {
    // Si la tabla estaba totalmente vacía, insertamos el primer registro de configuración asignando idconfiguracion = 1
    consulta.prepare("INSERT INTO configuracion (idconfiguracion, recargoeq, precios_locales, vendedor_f1, vendedor_f2, vendedor_f3, vendedor_f4) "
                     "VALUES (1, ?, ?, ?, ?, ?, ?)");
    consulta.bindValue(0, datos.value("recargoeq", 0));
    consulta.bindValue(1, datos.value("precios_locales", 0));
    consulta.bindValue(2, datos.value("vendedor_f1"));
    consulta.bindValue(3, datos.value("vendedor_f2"));
    consulta.bindValue(4, datos.value("vendedor_f3"));
    consulta.bindValue(5, datos.value("vendedor_f4"));
    if (!consulta.exec()) {
      qDebug() << "Error al insertar configuración:" << consulta.lastError().text();
      return false;
    }
    return true;
  }
}

bool baseDatos::guardarDirectorios(QString base,
                                   QMap<QString, QString> directorios) {
  QSqlQuery consulta(QSqlDatabase::database(base));
  
  // Usamos una transacción para asegurar integridad si hay varios cambios
  QSqlDatabase::database(base).transaction();
  
  QMapIterator<QString, QString> it(directorios);
  while (it.hasNext()) {
    it.next();
    // Usamos INSERT ... ON DUPLICATE KEY UPDATE porque hemos añadido un índice UNIQUE en 'nombre'
    // Esto asegura que si el nombre ya existe, se actualiza la ruta; si no, se crea.
    consulta.prepare("INSERT INTO directorios (nombre, directorio) VALUES (?, ?) "
                     "ON DUPLICATE KEY UPDATE directorio = VALUES(directorio)");
    consulta.bindValue(0, it.key());
    consulta.bindValue(1, it.value());
    
    if (!consulta.exec()) {
      qWarning() << "Error al guardar directorio '" + it.key() + "':"
                 << consulta.lastError().text();
      QSqlDatabase::database(base).rollback();
      return false;
    }
  }
  
  return QSqlDatabase::database(base).commit();
}

QMap<QString, QString> baseDatos::cargarDirectorios(QString base) {
  QMap<QString, QString> resultado;
  QSqlQuery consulta(QSqlDatabase::database(base));
  if (!consulta.exec("SELECT nombre, directorio FROM directorios")) {
    qWarning() << "Error al cargar directorios:" << consulta.lastError().text();
    return resultado;
  }
  while (consulta.next()) {
    resultado.insert(consulta.value(0).toString(),
                     consulta.value(1).toString());
  }
  return resultado;
}

QString baseDatos::devolverDirectorio(QString tipo) {
  QString dir;
  QSqlQuery consulta(QSqlDatabase::database(conf->getConexionLocal()));
  consulta.prepare("SELECT directorio FROM directorios WHERE nombre = ?");
  consulta.bindValue(0, tipo);
  consulta.exec();
  if (consulta.first()) {
    dir = consulta.record().value(0).toString().trimmed();
  }
  // Valores predeterminados si no está configurado en la base de datos
  if (dir.isEmpty()) {
    if (tipo == "imagenes") {
      dir = QDir("/opt/tienda/imagenes").exists() ? "/opt/tienda/imagenes" : "./imagenes";
    } else if (tipo == "documentos") {
      dir = "./documentos";
    } else if (tipo == "cseg") {
      dir = "./documentos/copiaSeg";
    }
  }
  // Si es una ruta relativa y no existe en el directorio de trabajo actual pero sí en el directorio base (/opt/tienda),
  // resolverla respecto al directorio base compartido
  if (!dir.isEmpty() && QFileInfo(dir).isRelative() && !QFileInfo::exists(dir)) {
    QString cleanRel = dir.startsWith("./") ? dir.mid(2) : dir;
    QString candidate = QDir(Configuracion::rutaDirectorioBase()).filePath(cleanRel);
    if (QFileInfo::exists(candidate)) {
      return candidate;
    }
  }
  return dir;
}

QString baseDatos::resolverRutaImagen(QString nombreFoto) {
    if (nombreFoto.isEmpty()) return "";
    
    // 1. Si la ruta ya es absoluta y el fichero existe, usarla tal cual
    if (QFileInfo(nombreFoto).isAbsolute() && QFile::exists(nombreFoto)) {
        return nombreFoto;
    }
    
    // 2. Si existe directamente como ruta relativa en el directorio actual
    if (QFile::exists(nombreFoto)) {
        return QFileInfo(nombreFoto).absoluteFilePath();
    }
    
    // 3. Obtener el directorio base de imágenes configurado
    QString baseDir = devolverDirectorio("imagenes");
    if (baseDir.isEmpty()) {
        baseDir = "./imagenes";
    }
    
    QDir d(baseDir);
    QString path = d.absoluteFilePath(nombreFoto);
    if (QFile::exists(path)) {
        return path;
    }
    
    // 4. Búsqueda en rutas relativas y absolutas habituales (incluyendo /opt/tienda)
    const QString rootBase = Configuracion::rutaDirectorioBase();
    QStringList rutasFallback = {
        QDir(rootBase).absoluteFilePath("imagenes/" + nombreFoto),
        QDir(rootBase).absoluteFilePath(nombreFoto),
        QDir::current().absoluteFilePath("imagenes/" + nombreFoto),
        QDir::current().absoluteFilePath("../imagenes/" + nombreFoto),
        QDir(QCoreApplication::applicationDirPath()).absoluteFilePath("imagenes/" + nombreFoto),
        QDir(QCoreApplication::applicationDirPath()).absoluteFilePath("../imagenes/" + nombreFoto),
        QDir(QCoreApplication::applicationDirPath()).absoluteFilePath(nombreFoto)
    };
    for (const QString &fallback : rutasFallback) {
        if (QFile::exists(fallback)) {
            return fallback;
        }
    }
    
    // Devolver la ruta absoluta combinando el directorio base y el nombre del fichero
    return d.absoluteFilePath(nombreFoto);
}

QString baseDatos::nombreConexionMaster() {
  QString conn = (conf && !conf->getConexionLocal().isEmpty()) ? conf->getConexionLocal() : "DB";
  QSqlQuery consulta(QSqlDatabase::database(conn));
  if (consulta.exec("SELECT nombre, local FROM tiendas WHERE master = 1 OR master = '1' LIMIT 1") && consulta.next()) {
    QString nombre = consulta.value(0).toString().trimmed();
    bool esLocal = (consulta.value(1).toInt() == 1);
    // Si la tienda master es la propia tienda local, su conexión activa en Qt es conn ("DB")
    if (esLocal && !QSqlDatabase::contains(nombre)) {
      return conn;
    }
    return nombre;
  }
  return conn;
}

QString baseDatos::nombreConexionLocal() {
  QString conn = (conf && !conf->getConexionLocal().isEmpty()) ? conf->getConexionLocal() : "DB";
  QSqlQuery consulta(QSqlDatabase::database(conn));
  if (consulta.exec("SELECT nombre FROM tiendas WHERE local = 1 OR local = '1' LIMIT 1") && consulta.next()) {
    return consulta.value(0).toString().trimmed();
  }
  return conn;
}

bool baseDatos::copiaSeguridad(QString base, QString nombre) {
  qDebug() << "Funcion copia de segurudad activada con el nombre: " + nombre;
  QStringList argumentos;
  argumentos << "--host=" + QSqlDatabase::database(base).hostName()
             << "--port=" + QString::number(QSqlDatabase::database(base).port())
             << "--user=" + QSqlDatabase::database(base).userName()
             << QSqlDatabase::database(base).databaseName();
  
  // Impresión en logs de depuración ocultando la contraseña para mayor seguridad (SEC-04)
  qDebug() << argumentos << "(--password=********)";

  // SEC-10: Objeto local en pila en vez de new para evitar memory leak
  QProcess process;

  // Se inyecta la contraseña de forma segura en las variables de entorno del proceso hijo (SEC-04)
  QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
  env.insert("MYSQL_PWD", QSqlDatabase::database(base).password());
  process.setProcessEnvironment(env);

  process.setStandardOutputFile(nombre);
  process.start("mysqldump", argumentos);
  // Limitar la espera a 120 segundos para evitar congelar indefinidamente la interfaz si mysqldump se bloquea
  if (process.waitForFinished(120000)) {
    const QFileInfo fi(nombre);
    if (process.exitStatus() == QProcess::NormalExit &&
        process.exitCode() == 0 && fi.exists() && fi.size() > 0) {
      qDebug() << "Completada sin errores el backup de:" << nombre
               << "(" << fi.size() << "bytes)";
      return true;
    }
    qWarning() << "Backup fallido (exitCode:" << process.exitCode()
               << ", tamaño:" << fi.size()
               << "):" << QString::fromUtf8(process.readAllStandardError());
    if (fi.exists() && fi.size() == 0) {
      QFile::remove(nombre);
    }
    return false;
  } else {
    process.kill();
    process.waitForFinished(3000);
    qDebug() << "Backup error o timeout tras 120s:";
    qDebug() << process.errorString();
  }

  return false;
}

bool baseDatos::insertarLog(const QString db, const QString &categoria,
                            const QString &usuario, const QString &mensaje) {
  if (!QSqlDatabase::database(db).isOpen()) {
    qWarning() << "No se puede registrar log: Base de datos no conectada.";
    return false;
  }

  QSqlQuery query(QSqlDatabase::database(db));
  query.prepare("INSERT INTO logs (categoria, usuario, mensaje) VALUES "
                "(:categoria, :usuario, :mensaje)");
  query.bindValue(":categoria", categoria);
  query.bindValue(":usuario", usuario);
  query.bindValue(":mensaje", mensaje);

  if (!query.exec()) {
    qWarning() << "Error al insertar log:" << query.lastError().text();
    return false;
  }
  return true;
}

QSqlQueryModel *baseDatos::consultarLog(const QString db,
                                        const QString &categoria,
                                        const QString &usuario,
                                        const QDateTime &desde,
                                        const QDateTime &hasta) {
  QString sql =
      "SELECT id, timestamp, categoria, usuario, mensaje FROM logs WHERE 1=1";

  if (!categoria.isEmpty())
    sql += " AND categoria = :categoria";

  if (!usuario.isEmpty())
    sql += " AND usuario = :usuario";

  if (desde.isValid())
    sql += " AND timestamp >= :desde";

  if (hasta.isValid())
    sql += " AND timestamp <= :hasta";

  sql += " ORDER BY timestamp DESC";

  QSqlQuery query(QSqlDatabase::database(db));
  query.prepare(sql);

  if (!categoria.isEmpty())
    query.bindValue(":categoria", categoria);
  if (!usuario.isEmpty())
    query.bindValue(":usuario", usuario);
  if (desde.isValid())
    query.bindValue(":desde", desde.toString("yyyy-MM-dd HH:mm:ss"));
  if (hasta.isValid())
    query.bindValue(":hasta", hasta.toString("yyyy-MM-dd HH:mm:ss"));

  if (!query.exec()) {
    qWarning() << "Error al consultar logs:" << query.lastError().text();
    return nullptr;
  }

  QSqlQueryModel *model = new QSqlQueryModel();
  model->setQuery(query);
  model->setHeaderData(0, Qt::Horizontal, "ID");
  model->setHeaderData(1, Qt::Horizontal, "Fecha");
  model->setHeaderData(2, Qt::Horizontal, "Categoría");
  model->setHeaderData(3, Qt::Horizontal, "Usuario");
  model->setHeaderData(4, Qt::Horizontal, "Mensaje");

  return model;
}

QString baseDatos::obtenerUltimoHash(const QString db) {
  QSqlQuery query(QSqlDatabase::database(db));
  if (query.exec(
          "SELECT hash_actual FROM verifactu_logs ORDER BY id DESC LIMIT 1")) {
    if (query.next())
      return query.value(0).toString();
  }
  // Si no hay registros, devolver cadena vacía (la AEAT exige Huella vacía
  // en la cadena del primer registro de la serie).
  return QString();
}

/**
 * @brief Obtiene el último hash VeriFactu con bloqueo FOR UPDATE.
 *
 * Garantiza que dos puestos no lean el mismo hash antes de grabar
 * su ticket, lo que rompería la cadena de integridad VeriFactu.
 *
 * @warning DEBE llamarse dentro de una transacción activa (db.transaction()).
 * @param db Conexión a la base de datos (debe tener una transacción abierta).
 * @return El último hash almacenado, o cadena vacía si no hay registros.
 */
QString baseDatos::obtenerUltimoHashAtomico(QSqlDatabase db) {
  QSqlQuery query(db);
  // FOR UPDATE bloquea la fila del último registro para que otro puesto
  // que intente leerla espere a que esta transacción termine.
  if (query.exec(
          "SELECT hash_actual FROM verifactu_logs ORDER BY id DESC LIMIT 1 FOR UPDATE")) {
    if (query.next())
      return query.value(0).toString();
  }
  // Si no hay registros, devolver cadena vacía (la AEAT exige Huella vacía
  // en la cadena del primer registro de la serie).
  return QString();
}

QStringList baseDatos::obtenerUltimoRegistroVerifactuAtomico(QSqlDatabase db) {
  QSqlQuery query(db);
  // FOR UPDATE bloquea la fila del último registro para que otro puesto
  // que intente leerla espere a que esta transacción termine.
  if (query.exec("SELECT hash_actual, id_factura, "
                 "DATE_FORMAT(fecha_hora, '%Y-%m-%d %H:%i:%s') "
                 "FROM verifactu_logs ORDER BY id DESC LIMIT 1 FOR UPDATE")) {
    if (query.next()) {
      return QStringList()
          << query.value(0).toString()
          << query.value(1).toString()
          << query.value(2).toString();
    }
  }
  return QStringList();
}

QString baseDatos::registrarTickeckVerifactu(
    const QString db, const int ticket, const QString fecha, const QString hora,
    const QString hashActual, const QString hashAnterior,
    const QString datosFactura, const int ususario, const int estadoEnvio) {
  QSqlQuery query(QSqlDatabase::database(db));
  query.prepare("INSERT INTO verifactu_logs (id_factura, fecha_hora, "
                "hash_actual, hash_anterior, "
                "cadena_firmada, usuario, estado_envio) "
                "VALUES (:ticket, :fecha_hora, :hash_actual, :hash_anterior, "
                ":cadena_firmada, :usuario, :estado_envio)");
  query.bindValue(":ticket", ticket);
  query.bindValue(":fecha_hora", fecha + " " + hora);
  query.bindValue(":hash_actual", hashActual);
  query.bindValue(":hash_anterior", hashAnterior);
  query.bindValue(":cadena_firmada", datosFactura);
  query.bindValue(":usuario", ususario); // campo usuario
  query.bindValue(":estado_envio", estadoEnvio);

  if (!query.exec()) {
    qWarning() << "Error al insertar en verifactu_logs:"
               << query.lastError().text();
    return "";
  }

  return hashActual;
}

QStringList baseDatos::datosTiendaLocal(QString db) {
  QStringList datos;
  QSqlQuery consulta(QSqlDatabase::database(db));
  if (!consulta.exec("SELECT * FROM tiendas WHERE local = 1 OR local = '1'") || !consulta.first()) {
    QMessageBox msg;
    msg.setText("Error");
    msg.setInformativeText("No se ha podido recuperar los datos de la tienda");
    msg.exec();
    return datos;
  }
  QSqlRecord resultado = consulta.record();
  for (int i = 0; i < resultado.count(); i++) {
    datos << resultado.value(i).toString();
  }
  return datos;
}

// ============================================================
// FUNCIONES NOTAS
// ============================================================

bool baseDatos::crearNota(const QString &db, const QString &titulo,
                          const QString &descripcion, const QString &usuario,
                          const QString &fechaLimite,
                          const QString &prioridad) {
  if (!QSqlDatabase::database(db).isOpen())
    return false;
  QSqlQuery q(QSqlDatabase::database(db));
  q.prepare("INSERT INTO notas (titulo, descripcion, usuario, fecha_limite, "
            "estado, prioridad) "
            "VALUES (:titulo, :descripcion, :usuario, :fechaLimite, "
            "'Pendiente', :prioridad)");
  q.bindValue(":titulo", titulo);
  q.bindValue(":descripcion", descripcion);
  q.bindValue(":usuario", usuario);
  q.bindValue(":fechaLimite", fechaLimite.isEmpty() ? QVariant() : QVariant(fechaLimite));
  q.bindValue(":prioridad", prioridad.isEmpty() ? "Normal" : prioridad);
  if (!q.exec()) {
    qWarning() << "Error al crear nota:" << q.lastError().text();
    return false;
  }
  return true;
}

bool baseDatos::actualizarEstadoNota(const QString &db, int idNota,
                                     const QString &estado) {
  if (!QSqlDatabase::database(db).isOpen())
    return false;
  QSqlQuery q(QSqlDatabase::database(db));
  q.prepare("UPDATE notas SET estado = :estado WHERE id = :id");
  q.bindValue(":estado", estado);
  q.bindValue(":id", idNota);
  if (!q.exec()) {
    qWarning() << "Error al actualizar estado nota:" << q.lastError().text();
    return false;
  }
  return true;
}

bool baseDatos::actualizarPrioridadNota(const QString &db, int idNota,
                                        const QString &prioridad) {
  if (!QSqlDatabase::database(db).isOpen())
    return false;
  QSqlQuery q(QSqlDatabase::database(db));
  q.prepare("UPDATE notas SET prioridad = :prioridad WHERE id = :id");
  q.bindValue(":prioridad", prioridad);
  q.bindValue(":id", idNota);
  if (!q.exec()) {
    qWarning() << "Error al actualizar prioridad nota:" << q.lastError().text();
    return false;
  }
  return true;
}

bool baseDatos::editarNota(const QString &db, int idNota, const QString &titulo,
                           const QString &descripcion,
                           const QString &fechaLimite,
                           const QString &prioridad) {
  if (!QSqlDatabase::database(db).isOpen())
    return false;
  QSqlQuery q(QSqlDatabase::database(db));
  q.prepare(
      "UPDATE notas SET titulo = :titulo, descripcion = :descripcion, "
      "fecha_limite = :fechaLimite, prioridad = :prioridad WHERE id = :id");
  q.bindValue(":titulo", titulo);
  q.bindValue(":descripcion", descripcion);
  q.bindValue(":fechaLimite", fechaLimite.isEmpty() ? QVariant() : QVariant(fechaLimite));
  q.bindValue(":prioridad", prioridad);
  q.bindValue(":id", idNota);
  if (!q.exec()) {
    qWarning() << "Error al editar nota:" << q.lastError().text();
    return false;
  }
  return true;
}

bool baseDatos::eliminarNota(const QString &db, int idNota) {
  if (!QSqlDatabase::database(db).isOpen())
    return false;
  QSqlQuery q(QSqlDatabase::database(db));
  q.prepare("DELETE FROM notas WHERE id = :id");
  q.bindValue(":id", idNota);
  if (!q.exec()) {
    qWarning() << "Error al eliminar nota:" << q.lastError().text();
    return false;
  }
  return true;
}

QSqlQueryModel *baseDatos::consultarNotas(const QString &db,
                                          const QString &filtroEstado) {
  QString sql =
      "SELECT id, prioridad, titulo, usuario, "
      "DATE_FORMAT(fecha_creacion, '%Y-%m-%d %H:%i') AS fecha_creacion, "
      "IFNULL(DATE_FORMAT(fecha_limite, '%Y-%m-%d'), '') AS fecha_limite, "
      "estado, descripcion "
      "FROM notas";
  const bool filtrarEstado = !filtroEstado.isEmpty() && filtroEstado != "Todas";
  if (filtrarEstado)
    sql += " WHERE estado = :estado";
  sql +=
      " ORDER BY FIELD(prioridad,'Alta','Normal','Baja'), fecha_creacion DESC";

  QSqlQuery query(QSqlDatabase::database(db));
  query.prepare(sql);
  if (filtrarEstado)
    query.bindValue(":estado", filtroEstado);
  query.exec();
  if (query.lastError().isValid())
    qWarning() << "Error al consultar notas:" << query.lastError().text();

  QSqlQueryModel *model = new QSqlQueryModel();
  model->setQuery(query);
  model->setHeaderData(0, Qt::Horizontal, "ID");
  model->setHeaderData(1, Qt::Horizontal, "Prioridad");
  model->setHeaderData(2, Qt::Horizontal, "Título");
  model->setHeaderData(3, Qt::Horizontal, "Usuario");
  model->setHeaderData(4, Qt::Horizontal, "Creada");
  model->setHeaderData(5, Qt::Horizontal, "Límite");
  model->setHeaderData(6, Qt::Horizontal, "Estado");
  model->setHeaderData(7, Qt::Horizontal, "Descripción");
  return model;
}

int baseDatos::contarNotasPendientes(const QString &db) {
  if (!QSqlDatabase::database(db).isOpen())
    return 0;
  QSqlQuery q(QSqlDatabase::database(db));
  q.exec("SELECT COUNT(*) FROM notas WHERE estado = 'Pendiente'");
  if (q.first())
    return q.value(0).toInt();
  return 0;
}

// ============================================================
// FUNCIONES ESTADÍSTICAS
// ============================================================

QSqlQuery baseDatos::estadisticasVentasPorPeriodo(const QString &db,
                                                  const QDate &desde,
                                                  const QDate &hasta,
                                                  const QString &agrupacion,
                                                  bool consolidado) {
  QString formatoFechaSQL;
  if (agrupacion == "dia")
    formatoFechaSQL = "DATE(fecha)";
  else if (agrupacion == "mes")
    formatoFechaSQL = "DATE_FORMAT(fecha, '%Y-%m')";
  else if (agrupacion == "anio")
    formatoFechaSQL = "YEAR(fecha)";
  else
    formatoFechaSQL = "DATE(fecha)";

  // En modo consolidado se combinan tickets y ticketss con UNION ALL
  // y se agrupa el resultado en una subconsulta para sumar ambas fuentes
  bool reallyConsolidado = consolidado && QSqlDatabase::database(db).tables().contains("ticketss");

  QString fuenteSQL;
  if (reallyConsolidado) {
    fuenteSQL = QString("(SELECT fecha, total FROM tickets WHERE fecha BETWEEN "
                        ":desde AND :hasta "
                        " UNION ALL "
                        " SELECT fecha, total FROM ticketss WHERE fecha "
                        "BETWEEN :desde2 AND :hasta2) AS t_union");
  } else {
    fuenteSQL = "tickets WHERE fecha BETWEEN :desde AND :hasta";
  }

  QString sql;
  if (reallyConsolidado) {
    sql = QString("SELECT %1 AS periodo, SUM(total) AS total_ventas "
                  "FROM %2 "
                  "GROUP BY periodo "
                  "ORDER BY periodo ASC")
              .arg(formatoFechaSQL, fuenteSQL);
  } else {
    sql = QString("SELECT %1 AS periodo, SUM(total) AS total_ventas "
                  "FROM %2 "
                  "GROUP BY periodo "
                  "ORDER BY periodo ASC")
              .arg(formatoFechaSQL, fuenteSQL);
  }

  QSqlQuery query(QSqlDatabase::database(db));
  query.prepare(sql);
  query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
  query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
  if (reallyConsolidado) {
    query.bindValue(":desde2", desde.toString("yyyy-MM-dd"));
    query.bindValue(":hasta2", hasta.toString("yyyy-MM-dd"));
  }
  query.exec();
  if (query.lastError().isValid())
    qDebug() << "Error en estadisticasVentasPorPeriodo:"
             << query.lastError().text();
  return query;
}

QSqlQuery baseDatos::estadisticasVentasPorUsuario(const QString &db,
                                                  const QDate &desde,
                                                  const QDate &hasta,
                                                  bool consolidado) {
  QSqlQuery query(QSqlDatabase::database(db));

  bool reallyConsolidado = consolidado && QSqlDatabase::database(db).tables().contains("ticketss");

  // En modo consolidado se unen tickets y ticketss antes de agrupar por usuario
  QString sql;
  if (reallyConsolidado) {
    sql = "SELECT u.nombre, SUM(t.total) AS total "
          "FROM (SELECT usuario, total FROM tickets WHERE fecha BETWEEN :desde "
          "AND :hasta "
          "      UNION ALL "
          "      SELECT usuario, total FROM ticketss WHERE fecha BETWEEN "
          ":desde2 AND :hasta2) AS t "
          "JOIN usuarios u ON t.usuario = u.id "
          "GROUP BY u.nombre ORDER BY total DESC";
  } else {
    sql = "SELECT u.nombre, SUM(t.total) AS total "
          "FROM tickets t JOIN usuarios u ON t.usuario = u.id "
          "WHERE t.fecha BETWEEN :desde AND :hasta "
          "GROUP BY u.nombre ORDER BY total DESC";
  }

  query.prepare(sql);
  query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
  query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
  if (reallyConsolidado) {
    query.bindValue(":desde2", desde.toString("yyyy-MM-dd"));
    query.bindValue(":hasta2", hasta.toString("yyyy-MM-dd"));
  }
  query.exec();
  if (query.lastError().isValid())
    qDebug() << "Error en estadisticasVentasPorUsuario:"
             << query.lastError().text();
  return query;
}

QSqlQuery baseDatos::estadisticasVentasPorFormaPago(const QString &db,
                                                    const QDate &desde,
                                                    const QDate &hasta,
                                                    bool consolidado) {
  QSqlQuery query(QSqlDatabase::database(db));

  bool reallyConsolidado = consolidado && QSqlDatabase::database(db).tables().contains("ticketss");

  // En modo consolidado se unen tickets y ticketss antes de agrupar por forma
  // de pago
  QString sql;
  if (reallyConsolidado) {
    sql = "SELECT fp.id , fp.tipo, SUM(t.total) AS total "
          "FROM (SELECT fpago, total FROM tickets WHERE fecha BETWEEN :desde "
          "AND :hasta "
          "      UNION ALL "
          "      SELECT fpago, total FROM ticketss WHERE fecha BETWEEN :desde2 "
          "AND :hasta2) AS t "
          "JOIN fpago fp ON t.fpago = fp.id "
          "GROUP BY fp.tipo ORDER BY total DESC";
  } else {
    sql = "SELECT fp.id , fp.tipo, SUM(t.total) AS total "
          "FROM tickets t JOIN fpago fp ON t.fpago = fp.id "
          "WHERE t.fecha BETWEEN :desde AND :hasta "
          "GROUP BY fp.tipo ORDER BY total DESC";
  }

  query.prepare(sql);
  query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
  query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
  if (reallyConsolidado) {
    query.bindValue(":desde2", desde.toString("yyyy-MM-dd"));
    query.bindValue(":hasta2", hasta.toString("yyyy-MM-dd"));
  }
  query.exec();
  if (query.lastError().isValid())
    qDebug() << "Error en estadisticasVentasPorFormaPago:"
             << query.lastError().text();
  return query;
}

QSqlQuery baseDatos::estadisticasVentasPorFamilia(const QString &dbName,
                                                  const QDate &desde,
                                                  const QDate &hasta,
                                                  bool consolidado) {
  QSqlDatabase db = QSqlDatabase::database(dbName);
  QSqlQuery query(db);

  // Verificamos si realmente podemos usar el modo consolidado (si existen las tablas históricas)
  bool reallyConsolidado = consolidado && db.tables().contains("lineasticketss") && 
                           db.tables().contains("ticketss");

  QString sql;
  if (reallyConsolidado) {
    sql = "SELECT COALESCE(f.id, 0) AS id_fam, "
          "COALESCE(f.descripcion, 'SIN FAMILIA') AS nombre_fam, "
          "ROUND(SUM(COALESCE(ltu.cantidad, 0) * COALESCE(ltu.precio, 0)), 2) AS "
          "total "
          "FROM ("
          "  SELECT lt.cod, lt.cantidad, lt.precio FROM lineasticket lt "
          "  JOIN tickets t ON lt.nticket = t.ticket "
          "  WHERE t.fecha BETWEEN :desde AND :hasta "
          "  UNION ALL "
          "  SELECT lt2.cod, lt2.cantidad, lt2.precio FROM lineasticketss lt2 "
          "  JOIN ticketss t2 ON lt2.nticket = t2.ticket "
          "  WHERE t2.fecha BETWEEN :desde2 AND :hasta2 "
          ") AS ltu "
          "JOIN articulos a ON ltu.cod = a.cod "
          "LEFT JOIN familias f ON a.familia = f.id "
          "GROUP BY id_fam, nombre_fam ORDER BY total DESC";
  } else {
    sql = "SELECT COALESCE(f.id, 0) AS id_fam, "
          "COALESCE(f.descripcion, 'SIN FAMILIA') AS nombre_fam, "
          "ROUND(SUM(COALESCE(lt.cantidad, 0) * COALESCE(lt.precio, 0)), 2) AS "
          "total "
          "FROM lineasticket lt "
          "JOIN tickets t ON lt.nticket = t.ticket "
          "JOIN articulos a ON lt.cod = a.cod "
          "LEFT JOIN familias f ON a.familia = f.id "
          "WHERE t.fecha BETWEEN :desde AND :hasta "
          "GROUP BY id_fam, nombre_fam ORDER BY total DESC";
  }

  query.prepare(sql);
  query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
  query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
  if (reallyConsolidado) {
    query.bindValue(":desde2", desde.toString("yyyy-MM-dd"));
    query.bindValue(":hasta2", hasta.toString("yyyy-MM-dd"));
  }
  query.exec();
  if (query.lastError().isValid())
    qDebug() << "Error en estadisticasVentasPorFamilia:"
             << query.lastError().text();
  return query;
}


QSqlQuery baseDatos::estadisticasTopArticulosVendidos(const QString &db,
                                                      const QDate &desde,
                                                      const QDate &hasta,
                                                      int limite,
                                                      bool consolidado) {
  // NOTA: MySQL no permite LIMIT con parámetros vinculados (bindValue),
  // por lo que se inyecta el valor como literal en la cadena SQL.
  QSqlQuery query(QSqlDatabase::database(db));
  QString sql;

  bool reallyConsolidado = consolidado && 
                           QSqlDatabase::database(db).tables().contains("ticketss") &&
                           QSqlDatabase::database(db).tables().contains("lineasticketss");

  if (reallyConsolidado) {
      sql = QString(
                "SELECT lt.cod, lt.descripcion, SUM(lt.cantidad) AS cantidad_total "
                "FROM (SELECT nticket, cod, descripcion, cantidad FROM lineasticket "
                "      UNION ALL "
                "      SELECT nticket, cod, descripcion, cantidad FROM lineasticketss) lt "
                "JOIN (SELECT ticket, fecha FROM tickets WHERE fecha BETWEEN :desde AND :hasta "
                "      UNION ALL "
                "      SELECT ticket, fecha FROM ticketss WHERE fecha BETWEEN :desde2 AND :hasta2) t "
                "ON lt.nticket = t.ticket "
                "GROUP BY lt.cod, lt.descripcion ORDER BY cantidad_total DESC "
                "LIMIT %1")
                .arg(limite);
  } else {
      sql = QString(
                "SELECT lt.cod, lt.descripcion, SUM(lt.cantidad) AS cantidad_total "
                "FROM lineasticket lt "
                "JOIN tickets t ON lt.nticket = t.ticket "
                "WHERE t.fecha BETWEEN :desde AND :hasta "
                "GROUP BY lt.cod, lt.descripcion ORDER BY cantidad_total DESC "
                "LIMIT %1")
                .arg(limite);
  }

  query.prepare(sql);
  query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
  query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
  if (reallyConsolidado) {
    query.bindValue(":desde2", desde.toString("yyyy-MM-dd"));
    query.bindValue(":hasta2", hasta.toString("yyyy-MM-dd"));
  }
  query.exec();
  if (query.lastError().isValid())
    qDebug() << "Error en estadisticasTopArticulosVendidos:"
             << query.lastError().text();
  return query;
}

QSqlQuery baseDatos::estadisticasTopArticulosRentables(const QString &db,
                                                       const QDate &desde,
                                                       const QDate &hasta,
                                                       int limite,
                                                       bool consolidado) {
  // NOTA: MySQL no permite LIMIT con parámetros vinculados (bindValue),
  // por lo que se inyecta el valor como literal en la cadena SQL.
  QSqlQuery query(QSqlDatabase::database(db));
  QString sql;

  bool reallyConsolidado = consolidado && 
                           QSqlDatabase::database(db).tables().contains("ticketss") &&
                           QSqlDatabase::database(db).tables().contains("lineasticketss");

  if (reallyConsolidado) {
      sql = QString(
          "SELECT lt.cod, lt.descripcion, ROUND(SUM(lt.cantidad * (lt.precio - "
          "COALESCE(a.precio_compra,0))), 2) AS rentabilidad "
          "FROM (SELECT nticket, cod, descripcion, cantidad, precio FROM lineasticket "
          "      UNION ALL "
          "      SELECT nticket, cod, descripcion, cantidad, precio FROM lineasticketss) lt "
          "JOIN (SELECT ticket, fecha FROM tickets WHERE fecha BETWEEN :desde AND :hasta "
          "      UNION ALL "
          "      SELECT ticket, fecha FROM ticketss WHERE fecha BETWEEN :desde2 AND :hasta2) t "
          "ON lt.nticket = t.ticket "
          "LEFT JOIN articulos a ON lt.cod = a.cod "
          "GROUP BY lt.cod, lt.descripcion ORDER BY rentabilidad DESC LIMIT %1")
          .arg(limite);
  } else {
      sql = QString(
          "SELECT lt.cod, lt.descripcion, ROUND(SUM(lt.cantidad * (lt.precio - "
          "COALESCE(a.precio_compra,0))), 2) AS rentabilidad "
          "FROM lineasticket lt JOIN tickets t ON lt.nticket = t.ticket "
          "LEFT JOIN articulos a ON lt.cod = a.cod "
          "WHERE t.fecha BETWEEN :desde AND :hasta "
          "GROUP BY lt.cod, lt.descripcion ORDER BY rentabilidad DESC LIMIT %1")
          .arg(limite);
  }

  query.prepare(sql);
  query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
  query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
  if (reallyConsolidado) {
    query.bindValue(":desde2", desde.toString("yyyy-MM-dd"));
    query.bindValue(":hasta2", hasta.toString("yyyy-MM-dd"));
  }
  query.exec();
  if (query.lastError().isValid())
    qDebug() << "Error en estadisticasTopArticulosRentables:"
             << query.lastError().text();
  return query;
}

QSqlQuery baseDatos::estadisticasArticulosSinMovimiento(const QString &db,
                                                        int diasSinVenta) {
  // Devuelve los artículos que no se han vendido en los últimos X días o nunca,
  // calculando el stock real consolidado desde la tabla de lotes
  QSqlQuery query(QSqlDatabase::database(db));
  query.prepare("SELECT a.cod, a.descripcion, "
                "COALESCE(SUM(l.cantidad), 0) AS stock, a.ultima_venta "
                "FROM articulos a "
                "LEFT JOIN lotes l ON a.cod = l.ean "
                "WHERE a.ultima_venta IS NULL OR DATEDIFF(CURRENT_DATE(), "
                "a.ultima_venta) >= :dias "
                "GROUP BY a.cod, a.descripcion, a.ultima_venta "
                "ORDER BY a.ultima_venta ASC, stock DESC");
  query.bindValue(":dias", diasSinVenta);
  query.exec();
  if (query.lastError().isValid())
    qDebug() << "Error en estadisticasArticulosSinMovimiento:"
             << query.lastError().text();
  return query;
}

QSqlQuery baseDatos::estadisticasMejoresClientes(const QString &db,
                                                 const QDate &desde,
                                                 const QDate &hasta, int limite,
                                                 bool consolidado) {
  // NOTA: MySQL no permite LIMIT con parámetros vinculados (bindValue),
  // por lo que se inyecta el valor como literal en la cadena SQL.
  QSqlQuery query(QSqlDatabase::database(db));
  QString sql;

  bool reallyConsolidado = consolidado && QSqlDatabase::database(db).tables().contains("ticketss");

  // En modo consolidado se suman las compras de tickets y ticketss por cliente
  if (reallyConsolidado) {
    sql = QString("SELECT c.nif, CONCAT(c.nombre, ' ', c.apellidos) AS "
                  "nombre_completo, SUM(t.total) AS total_compras "
                  "FROM ("
                  "  SELECT cliente, total FROM tickets "
                  "  WHERE fecha BETWEEN :desde AND :hasta AND cliente != 0 "
                  "AND cliente IS NOT NULL "
                  "  UNION ALL "
                  "  SELECT cliente, total FROM ticketss "
                  "  WHERE fecha BETWEEN :desde2 AND :hasta2 AND cliente != 0 "
                  "AND cliente IS NOT NULL "
                  ") AS t "
                  "JOIN clientes c ON t.cliente = c.idCliente "
                  "GROUP BY c.idCliente ORDER BY total_compras DESC LIMIT %1")
              .arg(limite);
  } else {
    sql = QString("SELECT c.nif, CONCAT(c.nombre, ' ', c.apellidos) AS "
                  "nombre_completo, SUM(t.total) AS total_compras "
                  "FROM tickets t JOIN clientes c ON t.cliente = c.idCliente "
                  "WHERE t.fecha BETWEEN :desde AND :hasta AND t.cliente > 1 "
                  "AND t.cliente IS NOT NULL "
                  "GROUP BY c.idCliente ORDER BY total_compras DESC LIMIT %1")
              .arg(limite);
  }

  query.prepare(sql);
  query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
  query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
  if (reallyConsolidado) {
    query.bindValue(":desde2", desde.toString("yyyy-MM-dd"));
    query.bindValue(":hasta2", hasta.toString("yyyy-MM-dd"));
  }
  query.exec();
  if (query.lastError().isValid())
    qDebug() << "Error en estadisticasMejoresClientes:"
             << query.lastError().text();
  return query;
}

double baseDatos::estadisticasTotalVentas(const QString &db, const QDate &desde,
                                          const QDate &hasta,
                                          bool consolidado) {
  QSqlQuery query(QSqlDatabase::database(db));

  // En modo consolidado sumamos el total de tickets y ticketss
  bool reallyConsolidado = consolidado && QSqlDatabase::database(db).tables().contains("ticketss");

  if (reallyConsolidado) {
    query.prepare(
        "SELECT COALESCE(SUM(total), 0) FROM "
        "(SELECT total FROM tickets WHERE fecha BETWEEN :desde AND :hasta "
        " UNION ALL "
        " SELECT total FROM ticketss WHERE fecha BETWEEN :desde2 AND :hasta2) "
        "AS t_union");
    query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
    query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
    query.bindValue(":desde2", desde.toString("yyyy-MM-dd"));
    query.bindValue(":hasta2", hasta.toString("yyyy-MM-dd"));
  } else {
    query.prepare("SELECT COALESCE(SUM(total), 0) FROM tickets WHERE fecha "
                  "BETWEEN :desde AND :hasta");
    query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
    query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
  }

  if (query.exec() && query.first()) {
    return query.value(0).toDouble();
  }
  if (query.lastError().isValid())
    qDebug() << "Error en estadisticasTotalVentas:" << query.lastError().text();
  return 0.0;
}

int baseDatos::estadisticasNumeroTickets(const QString &db, const QDate &desde,
                                         const QDate &hasta, bool consolidado) {
  QSqlQuery query(QSqlDatabase::database(db));

  // En modo consolidado contamos tickets y ticketss
  bool reallyConsolidado = consolidado && QSqlDatabase::database(db).tables().contains("ticketss");

  if (reallyConsolidado) {
    query.prepare(
        "SELECT COUNT(*) FROM "
        "(SELECT ticket FROM tickets WHERE fecha BETWEEN :desde AND :hasta "
        " UNION ALL "
        " SELECT ticket FROM ticketss WHERE fecha BETWEEN :desde2 AND :hasta2) "
        "AS t_union");
    query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
    query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
    query.bindValue(":desde2", desde.toString("yyyy-MM-dd"));
    query.bindValue(":hasta2", hasta.toString("yyyy-MM-dd"));
  } else {
    query.prepare(
        "SELECT COUNT(*) FROM tickets WHERE fecha BETWEEN :desde AND :hasta");
    query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
    query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
  }

  if (query.exec() && query.first()) {
    return query.value(0).toInt();
  }
  if (query.lastError().isValid())
    qDebug() << "Error en estadisticasNumeroTickets:"
             << query.lastError().text();
  return 0;
}

int baseDatos::estadisticasTotalArticulosStock(const QString &db) {
  QSqlQuery query(QSqlDatabase::database(db));
  query.prepare(
      "SELECT COALESCE(SUM(cantidad), 0) FROM lotes"); // El stock real es la
                                                       // suma de lotes
  if (query.exec() && query.first()) {
    return query.value(0).toInt();
  }
  if (query.lastError().isValid())
    qDebug() << "Error en estadisticasTotalArticulosStock:"
             << query.lastError().text();
  return 0;
}

int baseDatos::estadisticasClientesActivos(const QString &db,
                                           const QDate &desde,
                                           const QDate &hasta,
                                           bool consolidado) {
  QSqlQuery query(QSqlDatabase::database(db));

  // En modo consolidado cuenta los clientes distintos de tickets y ticketss
  if (consolidado) {
    query.prepare(
        "SELECT COUNT(DISTINCT cliente) FROM "
        "(SELECT cliente FROM tickets WHERE fecha BETWEEN :desde AND :hasta "
        "AND cliente IS NOT NULL AND cliente > 0 "
        " UNION ALL "
        " SELECT cliente FROM ticketss WHERE fecha BETWEEN :desde2 AND :hasta2 "
        "AND cliente IS NOT NULL AND cliente > 0) AS t_union");
    query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
    query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
    query.bindValue(":desde2", desde.toString("yyyy-MM-dd"));
    query.bindValue(":hasta2", hasta.toString("yyyy-MM-dd"));
  } else {
    // Excluimos el idCliente = 1 (Cliente contado) para contabilizar solo clientes identificados
    query.prepare(
        "SELECT COUNT(DISTINCT cliente) FROM tickets WHERE fecha BETWEEN "
        ":desde AND :hasta AND cliente IS NOT NULL AND cliente > 1");
    query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
    query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
  }

  if (query.exec() && query.first()) {
    return query.value(0).toInt();
  }
  if (query.lastError().isValid())
    qDebug() << "Error en estadisticasClientesActivos:"
             << query.lastError().text();
  return 0;
}

double baseDatos::estadisticasTotalCompras(const QString &db,
                                           const QDate &desde,
                                           const QDate &hasta) {
  QSqlQuery query(QSqlDatabase::database(db));
  // Contabilizar todas las compras recibidas (facturas y albaranes sin facturar) desde pedidos
  query.prepare("SELECT COALESCE(SUM(total), 0) FROM pedidos WHERE "
                "fechaPedido BETWEEN :desde AND :hasta");
  query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
  query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
  if (query.exec() && query.first()) {
    return query.value(0).toDouble();
  }
  if (query.lastError().isValid())
    qDebug() << "Error en estadisticasTotalCompras:"
             << query.lastError().text();
  return 0.0;
}

int baseDatos::estadisticasNumeroPedidos(const QString &db, const QDate &desde,
                                         const QDate &hasta) {
  QSqlQuery query(QSqlDatabase::database(db));
  query.prepare("SELECT COUNT(*) FROM pedidos WHERE fechaPedido BETWEEN :desde "
                "AND :hasta");
  query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
  query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
  if (query.exec() && query.first()) {
    return query.value(0).toInt();
  }
  if (query.lastError().isValid())
    qDebug() << "Error en estadisticasNumeroPedidos:"
             << query.lastError().text();
  return 0;
}

// ─────────────────────────────────────────────────────────────────────────────
// Estadísticas optimizadas en la NUBE (SyncManager::CONEXION_NUBE)
// ─────────────────────────────────────────────────────────────────────────────

/**
 * @brief Obtiene una conexión activa a la base de datos central en la nube.
 * Verifica si el socket sigue vivo mediante un ping ("SELECT 1") y, si el servidor
 * cerró la conexión por inactividad ("Server has gone away"), la reabre automáticamente.
 */
QSqlDatabase baseDatos::obtenerConexionNube() {
  if (!QSqlDatabase::contains(SyncManager::CONEXION_NUBE)) {
    if (SyncManager::instance()) {
      SyncManager::instance()->conectarNube();
    }
    if (!QSqlDatabase::contains(SyncManager::CONEXION_NUBE)) {
      return QSqlDatabase();
    }
  }
  QSqlDatabase db = QSqlDatabase::database(SyncManager::CONEXION_NUBE);
  if (!db.isOpen()) {
    if (!db.open()) {
      if (SyncManager::instance()) {
        SyncManager::instance()->conectarNube();
        db = QSqlDatabase::database(SyncManager::CONEXION_NUBE);
      }
      if (!db.isOpen()) return QSqlDatabase();
    }
  }

  // Comprobar que la conexión responde físicamente
  QSqlQuery ping(db);
  if (!ping.exec("SELECT 1")) {
    qDebug() << "Conexión Nube inactiva o cerrada por el servidor. Reconectando...";
    db.close();
    if (!db.open()) {
      if (SyncManager::instance()) {
        SyncManager::instance()->conectarNube();
        db = QSqlDatabase::database(SyncManager::CONEXION_NUBE);
      }
      if (!db.isOpen()) {
        qWarning() << "Error al reabrir conexión Nube:" << db.lastError().text();
        return QSqlDatabase();
      }
    }
  }
  return db;
}

/**
 * @brief Obtiene el total de ventas acumulado en la nube en un rango de fechas.
 * @param desde Fecha de inicio ("yyyy-MM-dd").
 * @param hasta Fecha de fin ("yyyy-MM-dd").
 * @param idTienda ID de la tienda (> 0 para tienda individual, <= 0 para global).
 * @return Importe total vendido en euros.
 */
double baseDatos::estadisticasTotalVentasNube(const QDate &desde, const QDate &hasta, int idTienda) {
  QSqlDatabase db = obtenerConexionNube();
  if (!db.isValid() || !db.isOpen()) {
    return 0.0;
  }
  QSqlQuery query(db);
  if (idTienda > 0) {
    query.prepare("SELECT COALESCE(SUM(total), 0) FROM tickets_nube "
                  "WHERE fecha BETWEEN :desde AND :hasta AND id_tienda = :idTienda");
    query.bindValue(":idTienda", idTienda);
  } else {
    query.prepare("SELECT COALESCE(SUM(total), 0) FROM tickets_nube "
                  "WHERE fecha BETWEEN :desde AND :hasta");
  }
  query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
  query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
  if (query.exec() && query.first()) {
    return query.value(0).toDouble();
  }
  if (query.lastError().isValid()) {
    qDebug() << "Error en estadisticasTotalVentasNube:" << query.lastError().text();
  }
  return 0.0;
}

/**
 * @brief Obtiene el número total de tickets registrados en la nube en un rango de fechas.
 * @param desde Fecha de inicio ("yyyy-MM-dd").
 * @param hasta Fecha de fin ("yyyy-MM-dd").
 * @param idTienda ID de la tienda (> 0 para tienda individual, <= 0 para global).
 * @return Cantidad de tickets emitidos.
 */
int baseDatos::estadisticasNumeroTicketsNube(const QDate &desde, const QDate &hasta, int idTienda) {
  QSqlDatabase db = obtenerConexionNube();
  if (!db.isValid() || !db.isOpen()) {
    return 0;
  }
  QSqlQuery query(db);
  if (idTienda > 0) {
    query.prepare("SELECT COUNT(*) FROM tickets_nube "
                  "WHERE fecha BETWEEN :desde AND :hasta AND id_tienda = :idTienda");
    query.bindValue(":idTienda", idTienda);
  } else {
    query.prepare("SELECT COUNT(*) FROM tickets_nube "
                  "WHERE fecha BETWEEN :desde AND :hasta");
  }
  query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
  query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
  if (query.exec() && query.first()) {
    return query.value(0).toInt();
  }
  if (query.lastError().isValid()) {
    qDebug() << "Error en estadisticasNumeroTicketsNube:" << query.lastError().text();
  }
  return 0;
}

/**
 * @brief Obtiene el importe total de compras/pedidos a proveedores en la nube.
 * @param desde Fecha de inicio ("yyyy-MM-dd").
 * @param hasta Fecha de fin ("yyyy-MM-dd").
 * @param idTienda ID de la tienda (> 0 para tienda individual, <= 0 para global).
 * @return Importe total de compras en euros.
 */
double baseDatos::estadisticasTotalComprasNube(const QDate &desde, const QDate &hasta, int idTienda) {
  QSqlDatabase db = obtenerConexionNube();
  if (!db.isValid() || !db.isOpen()) {
    return 0.0;
  }
  QSqlQuery query(db);
  if (idTienda > 0) {
    query.prepare("SELECT COALESCE(SUM(total), 0) FROM pedidos_nube "
                  "WHERE fechaPedido BETWEEN :desde AND :hasta AND id_tienda = :idTienda");
    query.bindValue(":idTienda", idTienda);
  } else {
    query.prepare("SELECT COALESCE(SUM(total), 0) FROM pedidos_nube "
                  "WHERE fechaPedido BETWEEN :desde AND :hasta");
  }
  query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
  query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
  if (query.exec() && query.first()) {
    return query.value(0).toDouble();
  }
  if (query.lastError().isValid()) {
    qDebug() << "Error en estadisticasTotalComprasNube:" << query.lastError().text();
  }
  return 0.0;
}

/**
 * @brief Obtiene el número de clientes con compras activas (excluyendo cliente anónimo/contado).
 * @param desde Fecha de inicio ("yyyy-MM-dd").
 * @param hasta Fecha de fin ("yyyy-MM-dd").
 * @param idTienda ID de la tienda (> 0 para tienda individual, <= 0 para global).
 * @return Número de clientes distintos activos.
 */
int baseDatos::estadisticasClientesActivosNube(const QDate &desde, const QDate &hasta, int idTienda) {
  QSqlDatabase db = obtenerConexionNube();
  if (!db.isValid() || !db.isOpen()) {
    return 0;
  }
  QSqlQuery query(db);
  if (idTienda > 0) {
    query.prepare("SELECT COUNT(DISTINCT cliente) FROM tickets_nube "
                  "WHERE fecha BETWEEN :desde AND :hasta AND cliente IS NOT NULL AND cliente > 1 "
                  "AND id_tienda = :idTienda");
    query.bindValue(":idTienda", idTienda);
  } else {
    query.prepare("SELECT COUNT(DISTINCT cliente) FROM tickets_nube "
                  "WHERE fecha BETWEEN :desde AND :hasta AND cliente IS NOT NULL AND cliente > 1");
  }
  query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
  query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
  if (query.exec() && query.first()) {
    return query.value(0).toInt();
  }
  if (query.lastError().isValid()) {
    qDebug() << "Error en estadisticasClientesActivosNube:" << query.lastError().text();
  }
  return 0;
}

/**
 * @brief Obtiene el total de unidades de artículos en stock almacenados en la nube.
 * @param idTienda ID de la tienda (> 0 para tienda individual, <= 0 para global).
 * @return Total de unidades físicas en stock.
 */
int baseDatos::estadisticasTotalArticulosStockNube(int idTienda) {
  QSqlDatabase db = obtenerConexionNube();
  if (!db.isValid() || !db.isOpen()) {
    return 0;
  }
  QSqlQuery query(db);
  if (idTienda > 0) {
    query.prepare("SELECT COALESCE(SUM(cantidad), 0) FROM stock_tiendas_nube WHERE id_tienda = :idTienda");
    query.bindValue(":idTienda", idTienda);
  } else {
    query.prepare("SELECT COALESCE(SUM(cantidad), 0) FROM stock_tiendas_nube");
  }
  if (query.exec() && query.first()) {
    return query.value(0).toInt();
  }
  if (query.lastError().isValid()) {
    qDebug() << "Error en estadisticasTotalArticulosStockNube:" << query.lastError().text();
  }
  return 0;
}

/**
 * @brief Obtiene las ventas agrupadas por periodo temporal desde la nube para gráficos.
 * @param desde Fecha de inicio ("yyyy-MM-dd").
 * @param hasta Fecha de fin ("yyyy-MM-dd").
 * @param agrupacion "dia", "mes" o "anio".
 * @param idTienda ID de la tienda (> 0 para tienda individual, <= 0 para global).
 * @return QSqlQuery con columnas (periodo, total_ventas).
 */
QSqlQuery baseDatos::estadisticasVentasPorPeriodoNube(const QDate &desde, const QDate &hasta,
                                                      const QString &agrupacion, int idTienda) {
  QSqlDatabase db = obtenerConexionNube();
  if (!db.isValid() || !db.isOpen()) {
    return QSqlQuery();
  }
  QSqlQuery query(db);
  QString formatoFechaSQL = "DATE_FORMAT(fecha, '%Y-%m-%d')";
  if (agrupacion == "mes") {
    formatoFechaSQL = "DATE_FORMAT(fecha, '%Y-%m')";
  } else if (agrupacion == "anio") {
    formatoFechaSQL = "DATE_FORMAT(fecha, '%Y')";
  }

  QString sql;
  if (idTienda > 0) {
    QString tiendaCond = QString("id_tienda = %1").arg(idTienda);
    sql = QString("SELECT %1 AS periodo, SUM(total) AS total_ventas "
                  "FROM tickets_nube "
                  "WHERE fecha BETWEEN :desde AND :hasta AND %2 "
                  "GROUP BY periodo ORDER BY periodo ASC").arg(formatoFechaSQL, tiendaCond);
    query.prepare(sql);
  } else {
    sql = QString("SELECT %1 AS periodo, SUM(total) AS total_ventas "
                  "FROM tickets_nube "
                  "WHERE fecha BETWEEN :desde AND :hasta "
                  "GROUP BY periodo ORDER BY periodo ASC").arg(formatoFechaSQL);
    query.prepare(sql);
  }
  query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
  query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
  query.exec();
  if (query.lastError().isValid()) {
    qDebug() << "Error en estadisticasVentasPorPeriodoNube:" << query.lastError().text();
  }
  return query;
}

/**
 * @brief Obtiene el ranking de artículos más vendidos por cantidad desde la nube.
 * Aprovecha los índices directos de lineasticket_nube sin necesidad de JOIN con tickets.
 * @param desde Fecha de inicio ("yyyy-MM-dd").
 * @param hasta Fecha de fin ("yyyy-MM-dd").
 * @param limite Cantidad máxima de registros a retornar.
 * @param idTienda ID de la tienda (> 0 para tienda individual, <= 0 para global).
 * @return QSqlQuery con columnas (cod, descripcion, cantidad_total).
 */
QSqlQuery baseDatos::estadisticasTopArticulosVendidosNube(const QDate &desde, const QDate &hasta,
                                                           int limite, int idTienda) {
  QSqlDatabase db = obtenerConexionNube();
  if (!db.isValid() || !db.isOpen()) {
    return QSqlQuery();
  }
  QSqlQuery query(db);
  QString sql;
  if (idTienda > 0) {
    QString tiendaCond = QString("id_tienda = %1").arg(idTienda);
    sql = QString("SELECT cod, descripcion, SUM(cantidad) AS cantidad_total "
                  "FROM lineasticket_nube "
                  "WHERE fecha BETWEEN :desde AND :hasta AND %1 "
                  "GROUP BY cod, descripcion ORDER BY cantidad_total DESC "
                  "LIMIT %2").arg(tiendaCond).arg(limite);
    query.prepare(sql);
  } else {
    sql = QString("SELECT cod, descripcion, SUM(cantidad) AS cantidad_total "
                  "FROM lineasticket_nube "
                  "WHERE fecha BETWEEN :desde AND :hasta "
                  "GROUP BY cod, descripcion ORDER BY cantidad_total DESC "
                  "LIMIT %1").arg(limite);
    query.prepare(sql);
  }
  query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
  query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
  query.exec();
  if (query.lastError().isValid()) {
    qDebug() << "Error en estadisticasTopArticulosVendidosNube:" << query.lastError().text();
  }
  return query;
}

/**
 * @brief Obtiene los artículos más rentables (margen PVP - coste) desde la nube.
 * @param desde Fecha de inicio ("yyyy-MM-dd").
 * @param hasta Fecha de fin ("yyyy-MM-dd").
 * @param limite Cantidad máxima de registros.
 * @param idTienda ID de la tienda (> 0 para tienda individual, <= 0 para global).
 * @return QSqlQuery con columnas (cod, descripcion, rentabilidad).
 */
QSqlQuery baseDatos::estadisticasTopArticulosRentablesNube(const QDate &desde, const QDate &hasta,
                                                            int limite, int idTienda) {
  QSqlDatabase db = obtenerConexionNube();
  if (!db.isValid() || !db.isOpen()) {
    return QSqlQuery();
  }
  QSqlQuery query(db);
  QString sql;
  if (idTienda > 0) {
    QString tiendaCond = QString("lt.id_tienda = %1").arg(idTienda);
    sql = QString("SELECT lt.cod, lt.descripcion, "
                  "ROUND(SUM(lt.cantidad * (lt.precio - COALESCE(a.precio_compra, 0))), 2) AS rentabilidad "
                  "FROM lineasticket_nube lt "
                  "LEFT JOIN articulos a ON lt.cod = a.cod "
                  "WHERE lt.fecha BETWEEN :desde AND :hasta AND %1 "
                  "GROUP BY lt.cod, lt.descripcion ORDER BY rentabilidad DESC "
                  "LIMIT %2").arg(tiendaCond).arg(limite);
    query.prepare(sql);
  } else {
    sql = QString("SELECT lt.cod, lt.descripcion, "
                  "ROUND(SUM(lt.cantidad * (lt.precio - COALESCE(a.precio_compra, 0))), 2) AS rentabilidad "
                  "FROM lineasticket_nube lt "
                  "LEFT JOIN articulos a ON lt.cod = a.cod "
                  "WHERE lt.fecha BETWEEN :desde AND :hasta "
                  "GROUP BY lt.cod, lt.descripcion ORDER BY rentabilidad DESC "
                  "LIMIT %1").arg(limite);
    query.prepare(sql);
  }
  query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
  query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
  query.exec();
  if (query.lastError().isValid()) {
    qDebug() << "Error en estadisticasTopArticulosRentablesNube:" << query.lastError().text();
  }
  return query;
}

/**
 * @brief Obtiene el listado de mejores clientes por volumen de compra desde la nube.
 * @param desde Fecha de inicio ("yyyy-MM-dd").
 * @param hasta Fecha de fin ("yyyy-MM-dd").
 * @param limite Cantidad máxima de registros.
 * @param idTienda ID de la tienda (> 0 para tienda individual, <= 0 para global).
 * @return QSqlQuery con columnas (nif, nombre_completo, total_compras).
 */
QSqlQuery baseDatos::estadisticasMejoresClientesNube(const QDate &desde, const QDate &hasta,
                                                      int limite, int idTienda) {
  QSqlDatabase db = obtenerConexionNube();
  if (!db.isValid() || !db.isOpen()) {
    return QSqlQuery();
  }
  QSqlQuery query(db);
  QString sql;
  if (idTienda > 0) {
    QString tiendaCond = QString("t.id_tienda = %1").arg(idTienda);
    sql = QString("SELECT c.nif, TRIM(CONCAT(COALESCE(c.nombre, ''), ' ', COALESCE(c.apellidos, ''))) AS nombre_completo, "
                  "SUM(t.total) AS total_compras "
                  "FROM tickets_nube t "
                  "JOIN clientes c ON t.cliente = c.idCliente "
                  "WHERE t.fecha BETWEEN :desde AND :hasta AND t.cliente > 1 AND %1 "
                  "GROUP BY c.idCliente ORDER BY total_compras DESC "
                  "LIMIT %2").arg(tiendaCond).arg(limite);
    query.prepare(sql);
  } else {
    sql = QString("SELECT c.nif, TRIM(CONCAT(COALESCE(c.nombre, ''), ' ', COALESCE(c.apellidos, ''))) AS nombre_completo, "
                  "SUM(t.total) AS total_compras "
                  "FROM tickets_nube t "
                  "JOIN clientes c ON t.cliente = c.idCliente "
                  "WHERE t.fecha BETWEEN :desde AND :hasta AND t.cliente > 1 "
                  "GROUP BY c.idCliente ORDER BY total_compras DESC "
                  "LIMIT %1").arg(limite);
    query.prepare(sql);
  }
  query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
  query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
  query.exec();
  if (query.lastError().isValid()) {
    qDebug() << "Error en estadisticasMejoresClientesNube:" << query.lastError().text();
  }
  return query;
}

/**
 * @brief Obtiene las ventas acumuladas por usuario/vendedor desde la nube.
 * @param desde Fecha de inicio ("yyyy-MM-dd").
 * @param hasta Fecha de fin ("yyyy-MM-dd").
 * @param idTienda ID de la tienda (> 0 para tienda individual, <= 0 para global).
 * @return QSqlQuery con columnas (nombre, total).
 */
QSqlQuery baseDatos::estadisticasVentasPorUsuarioNube(const QDate &desde, const QDate &hasta, int idTienda) {
  QSqlDatabase db = obtenerConexionNube();
  if (!db.isValid() || !db.isOpen()) {
    return QSqlQuery();
  }
  QSqlQuery query(db);
  QString sql;
  if (idTienda > 0) {
    QString tiendaCond = QString("t.id_tienda = %1").arg(idTienda);
    sql = QString("SELECT u.nombre, SUM(t.total) AS total "
                  "FROM tickets_nube t "
                  "JOIN usuarios u ON t.usuario = u.id "
                  "WHERE t.fecha BETWEEN :desde AND :hasta AND %1 "
                  "GROUP BY u.nombre ORDER BY total DESC").arg(tiendaCond);
    query.prepare(sql);
  } else {
    sql = "SELECT u.nombre, SUM(t.total) AS total "
          "FROM tickets_nube t "
          "JOIN usuarios u ON t.usuario = u.id "
          "WHERE t.fecha BETWEEN :desde AND :hasta "
          "GROUP BY u.nombre ORDER BY total DESC";
    query.prepare(sql);
  }
  query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
  query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
  query.exec();
  if (query.lastError().isValid()) {
    qDebug() << "Error en estadisticasVentasPorUsuarioNube:" << query.lastError().text();
  }
  return query;
}

/**
 * @brief Obtiene las ventas por forma de pago desde la nube.
 * @param desde Fecha de inicio ("yyyy-MM-dd").
 * @param hasta Fecha de fin ("yyyy-MM-dd").
 * @param idTienda ID de la tienda (> 0 para tienda individual, <= 0 para global).
 * @return QSqlQuery con columnas (id, tipo, total).
 */
QSqlQuery baseDatos::estadisticasVentasPorFormaPagoNube(const QDate &desde, const QDate &hasta, int idTienda) {
  QSqlDatabase db = obtenerConexionNube();
  if (!db.isValid() || !db.isOpen()) {
    return QSqlQuery();
  }
  QSqlQuery query(db);
  QString sql;
  if (idTienda > 0) {
    QString tiendaCond = QString("t.id_tienda = %1").arg(idTienda);
    sql = QString("SELECT fp.id, fp.tipo, SUM(t.total) AS total "
                  "FROM tickets_nube t "
                  "JOIN fpago fp ON t.fpago = fp.id "
                  "WHERE t.fecha BETWEEN :desde AND :hasta AND %1 "
                  "GROUP BY fp.tipo ORDER BY total DESC").arg(tiendaCond);
    query.prepare(sql);
  } else {
    sql = "SELECT fp.id, fp.tipo, SUM(t.total) AS total "
          "FROM tickets_nube t "
          "JOIN fpago fp ON t.fpago = fp.id "
          "WHERE t.fecha BETWEEN :desde AND :hasta "
          "GROUP BY fp.tipo ORDER BY total DESC";
    query.prepare(sql);
  }
  query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
  query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
  query.exec();
  if (query.lastError().isValid()) {
    qDebug() << "Error en estadisticasVentasPorFormaPagoNube:" << query.lastError().text();
  }
  return query;
}

/**
 * @brief Obtiene las ventas por familia de productos desde la nube.
 * @param desde Fecha de inicio ("yyyy-MM-dd").
 * @param hasta Fecha de fin ("yyyy-MM-dd").
 * @param idTienda ID de la tienda (> 0 para tienda individual, <= 0 para global).
 * @return QSqlQuery con columnas (id_fam, nombre_fam, total).
 */
QSqlQuery baseDatos::estadisticasVentasPorFamiliaNube(const QDate &desde, const QDate &hasta, int idTienda) {
  QSqlDatabase db = obtenerConexionNube();
  if (!db.isValid() || !db.isOpen()) {
    return QSqlQuery();
  }
  QSqlQuery query(db);
  QString sql;
  if (idTienda > 0) {
    QString tiendaCond = QString("lt.id_tienda = %1").arg(idTienda);
    sql = QString("SELECT COALESCE(f.id, 0) AS id_fam, "
                  "COALESCE(f.descripcion, 'SIN FAMILIA') AS nombre_fam, "
                  "ROUND(SUM(COALESCE(lt.cantidad, 0) * COALESCE(lt.precio, 0)), 2) AS total "
                  "FROM lineasticket_nube lt "
                  "JOIN articulos a ON lt.cod = a.cod "
                  "LEFT JOIN familias f ON a.familia = f.id "
                  "WHERE lt.fecha BETWEEN :desde AND :hasta AND %1 "
                  "GROUP BY id_fam, nombre_fam ORDER BY total DESC").arg(tiendaCond);
    query.prepare(sql);
  } else {
    sql = "SELECT COALESCE(f.id, 0) AS id_fam, "
          "COALESCE(f.descripcion, 'SIN FAMILIA') AS nombre_fam, "
          "ROUND(SUM(COALESCE(lt.cantidad, 0) * COALESCE(lt.precio, 0)), 2) AS total "
          "FROM lineasticket_nube lt "
          "JOIN articulos a ON lt.cod = a.cod "
          "LEFT JOIN familias f ON a.familia = f.id "
          "WHERE lt.fecha BETWEEN :desde AND :hasta "
          "GROUP BY id_fam, nombre_fam ORDER BY total DESC";
    query.prepare(sql);
  }
  query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
  query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
  query.exec();
  if (query.lastError().isValid()) {
    qDebug() << "Error en estadisticasVentasPorFamiliaNube:" << query.lastError().text();
  }
  return query;
}

/**
 * @brief Obtiene el desglose de ventas por franja horaria en la base de datos local o remota.
 * @param dbName Nombre de la conexión a la base de datos.
 * @param desde Fecha de inicio ("yyyy-MM-dd").
 * @param hasta Fecha de fin ("yyyy-MM-dd").
 * @param consolidado Si es true, incluye la tabla ticketss.
 * @return QSqlQuery con columnas (h, num_tickets, total_ventas).
 */
QSqlQuery baseDatos::estadisticasVentasPorHora(const QString &dbName, const QDate &desde,
                                               const QDate &hasta, bool consolidado) {
  QSqlDatabase db = QSqlDatabase::database(dbName);
  QSqlQuery query(db);

  bool reallyConsolidado = consolidado && db.tables().contains("ticketss");
  QString sql;
  if (reallyConsolidado) {
    sql = "SELECT HOUR(hora) AS h, COUNT(*) AS num_tickets, SUM(total) AS total_ventas "
          "FROM ("
          "  SELECT hora, total FROM tickets WHERE fecha BETWEEN :desde AND :hasta "
          "  UNION ALL "
          "  SELECT hora, total FROM ticketss WHERE fecha BETWEEN :desde2 AND :hasta2 "
          ") AS t "
          "GROUP BY h ORDER BY h ASC";
  } else {
    sql = "SELECT HOUR(hora) AS h, COUNT(*) AS num_tickets, SUM(total) AS total_ventas "
          "FROM tickets "
          "WHERE fecha BETWEEN :desde AND :hasta "
          "GROUP BY h ORDER BY h ASC";
  }

  query.prepare(sql);
  query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
  query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
  if (reallyConsolidado) {
    query.bindValue(":desde2", desde.toString("yyyy-MM-dd"));
    query.bindValue(":hasta2", hasta.toString("yyyy-MM-dd"));
  }
  query.exec();
  if (query.lastError().isValid()) {
    qDebug() << "Error en estadisticasVentasPorHora:" << query.lastError().text();
  }
  return query;
}

/**
 * @brief Obtiene el desglose de ventas por franja horaria desde la nube central.
 * @param desde Fecha de inicio ("yyyy-MM-dd").
 * @param hasta Fecha de fin ("yyyy-MM-dd").
 * @param idTienda ID de la tienda (> 0 para tienda individual, <= 0 para global).
 * @return QSqlQuery con columnas (h, num_tickets, total_ventas).
 */
QSqlQuery baseDatos::estadisticasVentasPorHoraNube(const QDate &desde, const QDate &hasta, int idTienda) {
  QSqlDatabase db = obtenerConexionNube();
  if (!db.isValid() || !db.isOpen()) {
    return QSqlQuery();
  }
  QSqlQuery query(db);

  QString sql;
  if (idTienda > 0) {
    sql = "SELECT HOUR(hora) AS h, COUNT(*) AS num_tickets, SUM(total) AS total_ventas "
          "FROM tickets_nube "
          "WHERE fecha BETWEEN :desde AND :hasta AND id_tienda = :idTienda "
          "GROUP BY h ORDER BY h ASC";
    query.prepare(sql);
    query.bindValue(":idTienda", idTienda);
  } else {
    sql = "SELECT HOUR(hora) AS h, COUNT(*) AS num_tickets, SUM(total) AS total_ventas "
          "FROM tickets_nube "
          "WHERE fecha BETWEEN :desde AND :hasta "
          "GROUP BY h ORDER BY h ASC";
    query.prepare(sql);
  }

  query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
  query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
  query.exec();
  if (query.lastError().isValid()) {
    qDebug() << "Error en estadisticasVentasPorHoraNube:" << query.lastError().text();
  }
  return query;
}

/**
 * @brief Obtiene el desglose de ventas por día de la semana (0=Lunes..6=Domingo) en local/remoto.
 * @param dbName Nombre de la conexión a la base de datos.
 * @param desde Fecha de inicio ("yyyy-MM-dd").
 * @param hasta Fecha de fin ("yyyy-MM-dd").
 * @param consolidado Si es true, incluye la tabla ticketss.
 * @return QSqlQuery con columnas (d, num_tickets, total_ventas).
 */
QSqlQuery baseDatos::estadisticasVentasPorDiaSemana(const QString &dbName, const QDate &desde,
                                                    const QDate &hasta, bool consolidado) {
  QSqlDatabase db = QSqlDatabase::database(dbName);
  QSqlQuery query(db);

  bool reallyConsolidado = consolidado && db.tables().contains("ticketss");
  QString sql;
  if (reallyConsolidado) {
    sql = "SELECT WEEKDAY(fecha) AS d, COUNT(*) AS num_tickets, SUM(total) AS total_ventas "
          "FROM ("
          "  SELECT fecha, total FROM tickets WHERE fecha BETWEEN :desde AND :hasta "
          "  UNION ALL "
          "  SELECT fecha, total FROM ticketss WHERE fecha BETWEEN :desde2 AND :hasta2 "
          ") AS t "
          "GROUP BY d ORDER BY d ASC";
  } else {
    sql = "SELECT WEEKDAY(fecha) AS d, COUNT(*) AS num_tickets, SUM(total) AS total_ventas "
          "FROM tickets "
          "WHERE fecha BETWEEN :desde AND :hasta "
          "GROUP BY d ORDER BY d ASC";
  }

  query.prepare(sql);
  query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
  query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
  if (reallyConsolidado) {
    query.bindValue(":desde2", desde.toString("yyyy-MM-dd"));
    query.bindValue(":hasta2", hasta.toString("yyyy-MM-dd"));
  }
  query.exec();
  if (query.lastError().isValid()) {
    qDebug() << "Error en estadisticasVentasPorDiaSemana:" << query.lastError().text();
  }
  return query;
}

/**
 * @brief Obtiene el desglose de ventas por día de la semana (0=Lunes..6=Domingo) desde la nube.
 * @param desde Fecha de inicio ("yyyy-MM-dd").
 * @param hasta Fecha de fin ("yyyy-MM-dd").
 * @param idTienda ID de la tienda (> 0 para tienda individual, <= 0 para global).
 * @return QSqlQuery con columnas (d, num_tickets, total_ventas).
 */
QSqlQuery baseDatos::estadisticasVentasPorDiaSemanaNube(const QDate &desde, const QDate &hasta, int idTienda) {
  QSqlDatabase db = obtenerConexionNube();
  if (!db.isValid() || !db.isOpen()) {
    return QSqlQuery();
  }
  QSqlQuery query(db);

  QString sql;
  if (idTienda > 0) {
    sql = "SELECT WEEKDAY(fecha) AS d, COUNT(*) AS num_tickets, SUM(total) AS total_ventas "
          "FROM tickets_nube "
          "WHERE fecha BETWEEN :desde AND :hasta AND id_tienda = :idTienda "
          "GROUP BY d ORDER BY d ASC";
    query.prepare(sql);
    query.bindValue(":idTienda", idTienda);
  } else {
    sql = "SELECT WEEKDAY(fecha) AS d, COUNT(*) AS num_tickets, SUM(total) AS total_ventas "
          "FROM tickets_nube "
          "WHERE fecha BETWEEN :desde AND :hasta "
          "GROUP BY d ORDER BY d ASC";
    query.prepare(sql);
  }

  query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
  query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
  query.exec();
  if (query.lastError().isValid()) {
    qDebug() << "Error en estadisticasVentasPorDiaSemanaNube:" << query.lastError().text();
  }
  return query;
}

/**
 * @brief Obtiene la matriz cruzada de actividad Día x Hora (d: 0=Lunes..6=Domingo, h: 0..23).
 * @param dbName Conexión a la base de datos.
 * @param desde Fecha inicial ("yyyy-MM-dd").
 * @param hasta Fecha final ("yyyy-MM-dd").
 * @param consolidado Si es true, incluye ticketss.
 * @return QSqlQuery con columnas (d, h, num_tickets, total_ventas).
 */
QSqlQuery baseDatos::estadisticasMatrizDiaHora(const QString &dbName, const QDate &desde,
                                              const QDate &hasta, bool consolidado) {
  QSqlDatabase db = QSqlDatabase::database(dbName);
  QSqlQuery query(db);

  bool reallyConsolidado = consolidado && db.tables().contains("ticketss");
  QString sql;
  if (reallyConsolidado) {
    sql = "SELECT WEEKDAY(fecha) AS d, HOUR(hora) AS h, COUNT(*) AS num_tickets, SUM(total) AS total_ventas "
          "FROM ("
          "  SELECT fecha, hora, total FROM tickets WHERE fecha BETWEEN :desde AND :hasta "
          "  UNION ALL "
          "  SELECT fecha, hora, total FROM ticketss WHERE fecha BETWEEN :desde2 AND :hasta2 "
          ") AS t "
          "GROUP BY d, h ORDER BY d ASC, h ASC";
  } else {
    sql = "SELECT WEEKDAY(fecha) AS d, HOUR(hora) AS h, COUNT(*) AS num_tickets, SUM(total) AS total_ventas "
          "FROM tickets "
          "WHERE fecha BETWEEN :desde AND :hasta "
          "GROUP BY d, h ORDER BY d ASC, h ASC";
  }

  query.prepare(sql);
  query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
  query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
  if (reallyConsolidado) {
    query.bindValue(":desde2", desde.toString("yyyy-MM-dd"));
    query.bindValue(":hasta2", hasta.toString("yyyy-MM-dd"));
  }
  query.exec();
  if (query.lastError().isValid()) {
    qDebug() << "Error en estadisticasMatrizDiaHora:" << query.lastError().text();
  }
  return query;
}

/**
 * @brief Obtiene la matriz cruzada de actividad Día x Hora desde la nube central.
 * @param desde Fecha inicial ("yyyy-MM-dd").
 * @param hasta Fecha final ("yyyy-MM-dd").
 * @param idTienda ID de la tienda (> 0 para tienda individual, <= 0 para global).
 * @return QSqlQuery con columnas (d, h, num_tickets, total_ventas).
 */
QSqlQuery baseDatos::estadisticasMatrizDiaHoraNube(const QDate &desde, const QDate &hasta, int idTienda) {
  QSqlDatabase db = obtenerConexionNube();
  if (!db.isValid() || !db.isOpen()) {
    return QSqlQuery();
  }
  QSqlQuery query(db);

  QString sql;
  if (idTienda > 0) {
    sql = "SELECT WEEKDAY(fecha) AS d, HOUR(hora) AS h, COUNT(*) AS num_tickets, SUM(total) AS total_ventas "
          "FROM tickets_nube "
          "WHERE fecha BETWEEN :desde AND :hasta AND id_tienda = :idTienda "
          "GROUP BY d, h ORDER BY d ASC, h ASC";
    query.prepare(sql);
    query.bindValue(":idTienda", idTienda);
  } else {
    sql = "SELECT WEEKDAY(fecha) AS d, HOUR(hora) AS h, COUNT(*) AS num_tickets, SUM(total) AS total_ventas "
          "FROM tickets_nube "
          "WHERE fecha BETWEEN :desde AND :hasta "
          "GROUP BY d, h ORDER BY d ASC, h ASC";
    query.prepare(sql);
  }

  query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
  query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
  query.exec();
  if (query.lastError().isValid()) {
    qDebug() << "Error en estadisticasMatrizDiaHoraNube:" << query.lastError().text();
  }
  return query;
}

/**
 * @brief Obtiene la comparativa general de rendimiento y ventas entre todas las tiendas en la nube.
 * @param desde Fecha de inicio ("yyyy-MM-dd").
 * @param hasta Fecha de fin ("yyyy-MM-dd").
 * @return QSqlQuery con columnas (id_tienda, nombre_tienda, num_tickets, total_ventas, dias_activos).
 */
QSqlQuery baseDatos::estadisticasComparativaTiendasNube(const QDate &desde, const QDate &hasta) {
  QSqlDatabase db = obtenerConexionNube();
  if (!db.isValid() || !db.isOpen()) {
    return QSqlQuery();
  }
  QSqlQuery query(db);
  QString sql = "SELECT (CASE WHEN t.id_tienda = 0 THEN 1 ELSE t.id_tienda END) AS id_tienda_calc, "
                "       COALESCE(ti.nombre, CONCAT('Tienda ', (CASE WHEN t.id_tienda = 0 THEN 1 ELSE t.id_tienda END))) AS nombre_tienda, "
                "       COUNT(*) AS num_tickets, "
                "       COALESCE(SUM(t.total), 0) AS total_ventas, "
                "       COUNT(DISTINCT t.fecha) AS dias_activos "
                "FROM tickets_nube t "
                "LEFT JOIN tiendas ti ON (CASE WHEN t.id_tienda = 0 THEN 1 ELSE t.id_tienda END) = ti.id "
                "WHERE t.fecha BETWEEN :desde AND :hasta "
                "GROUP BY id_tienda_calc, nombre_tienda "
                "ORDER BY total_ventas DESC";

  query.prepare(sql);
  query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
  query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
  query.exec();
  if (query.lastError().isValid()) {
    qDebug() << "Error en estadisticasComparativaTiendasNube:" << query.lastError().text();
  }
  return query;
}

/**
 * @brief Obtiene el desglose de formas de pago por cada tienda en la nube.
 * @param desde Fecha de inicio ("yyyy-MM-dd").
 * @param hasta Fecha de fin ("yyyy-MM-dd").
 * @return QSqlQuery con columnas (id_tienda, nombre_tienda, forma_pago, es_efectivo, num_tickets, total_ventas).
 */
QSqlQuery baseDatos::estadisticasFormasPagoPorTiendaNube(const QDate &desde, const QDate &hasta) {
  QSqlDatabase db = obtenerConexionNube();
  if (!db.isValid() || !db.isOpen()) {
    return QSqlQuery();
  }
  QSqlQuery query(db);
  QString sql = "SELECT (CASE WHEN t.id_tienda = 0 THEN 1 ELSE t.id_tienda END) AS id_tienda_calc, "
                "       COALESCE(ti.nombre, CONCAT('Tienda ', (CASE WHEN t.id_tienda = 0 THEN 1 ELSE t.id_tienda END))) AS nombre_tienda, "
                "       COALESCE(f.tipo, 'Sin Especificar') AS forma_pago, "
                "       COALESCE(f.efectivo, 0) AS es_efectivo, "
                "       COUNT(*) AS num_tickets, "
                "       COALESCE(SUM(t.total), 0) AS total_ventas "
                "FROM tickets_nube t "
                "LEFT JOIN tiendas ti ON (CASE WHEN t.id_tienda = 0 THEN 1 ELSE t.id_tienda END) = ti.id "
                "LEFT JOIN fpago f ON t.fpago = f.id "
                "WHERE t.fecha BETWEEN :desde AND :hasta "
                "GROUP BY id_tienda_calc, nombre_tienda, t.fpago, f.tipo, f.efectivo "
                "ORDER BY id_tienda_calc ASC, total_ventas DESC";

  query.prepare(sql);
  query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
  query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
  query.exec();
  if (query.lastError().isValid()) {
    qDebug() << "Error en estadisticasFormasPagoPorTiendaNube:" << query.lastError().text();
  }
  return query;
}

/**
 * @brief Obtiene la evolución temporal de facturación comparada por cada tienda.
 * @param desde Fecha de inicio ("yyyy-MM-dd").
 * @param hasta Fecha de fin ("yyyy-MM-dd").
 * @param agrupacion "dia", "semana" o "mes".
 * @return QSqlQuery con columnas (id_tienda, nombre_tienda, periodo, num_tickets, total_ventas).
 */
QSqlQuery baseDatos::estadisticasEvolucionPorTiendaNube(const QDate &desde, const QDate &hasta,
                                                        const QString &agrupacion) {
  QSqlDatabase db = obtenerConexionNube();
  if (!db.isValid() || !db.isOpen()) {
    return QSqlQuery();
  }
  QSqlQuery query(db);

  QString fmtPeriodo = "%Y-%m";
  if (agrupacion == "dia") {
    fmtPeriodo = "%Y-%m-%d";
  } else if (agrupacion == "semana") {
    fmtPeriodo = "%X-S%V";
  }

  QString sql = QString("SELECT (CASE WHEN t.id_tienda = 0 THEN 1 ELSE t.id_tienda END) AS id_tienda_calc, "
                        "       COALESCE(ti.nombre, CONCAT('Tienda ', (CASE WHEN t.id_tienda = 0 THEN 1 ELSE t.id_tienda END))) AS nombre_tienda, "
                        "       DATE_FORMAT(t.fecha, '%1') AS periodo, "
                        "       COUNT(*) AS num_tickets, "
                        "       COALESCE(SUM(t.total), 0) AS total_ventas "
                        "FROM tickets_nube t "
                        "LEFT JOIN tiendas ti ON (CASE WHEN t.id_tienda = 0 THEN 1 ELSE t.id_tienda END) = ti.id "
                        "WHERE t.fecha BETWEEN :desde AND :hasta "
                        "GROUP BY id_tienda_calc, nombre_tienda, periodo "
                        "ORDER BY periodo ASC, total_ventas DESC").arg(fmtPeriodo);

  query.prepare(sql);
  query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
  query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
  query.exec();
  if (query.lastError().isValid()) {
    qDebug() << "Error en estadisticasEvolucionPorTiendaNube:" << query.lastError().text();
  }
  return query;
}

/**
 * @brief Lista las familias disponibles en la base de datos de la nube.
 * @return QSqlQuery con columnas (id, descripcion).
 */
QSqlQuery baseDatos::listaFamiliasNube() {
  QSqlDatabase db = obtenerConexionNube();
  if (!db.isValid() || !db.isOpen()) {
    return QSqlQuery();
  }
  QSqlQuery query(db);
  query.exec("SELECT id, descripcion FROM familias ORDER BY descripcion ASC");
  return query;
}

/**
 * @brief Obtiene el ranking detallado de productos por volumen de ventas y facturación en la nube.
 * @param desde Fecha de inicio ("yyyy-MM-dd").
 * @param hasta Fecha de fin ("yyyy-MM-dd").
 * @param idFamilia ID de la familia (o <= 0 para todas).
 * @param limite Máximo de registros a devolver.
 * @param idTienda ID de la tienda (o <= 0 para global).
 * @return QSqlQuery con (cod, descripcion, nombre_familia, cantidad_total, total_ventas, precio_medio).
 */
QSqlQuery baseDatos::estadisticasRankingProductosVentasNube(const QDate &desde, const QDate &hasta,
                                                            int idFamilia, int limite, int idTienda) {
  QSqlDatabase db = obtenerConexionNube();
  if (!db.isValid() || !db.isOpen()) {
    return QSqlQuery();
  }
  QSqlQuery query(db);

  QString where = "WHERE lt.fecha BETWEEN :desde AND :hasta ";
  if (idTienda > 0) {
    where += "AND lt.id_tienda = :idTienda ";
  }
  if (idFamilia > 0) {
    where += "AND a.familia = :idFamilia ";
  }

  QString limitClause = (limite > 0) ? QString("LIMIT %1").arg(limite) : "";

  QString sql = QString("SELECT lt.cod, "
                        "       lt.descripcion, "
                        "       COALESCE(fa.descripcion, 'Sin Familia') AS nombre_familia, "
                        "       SUM(lt.cantidad) AS cantidad_total, "
                        "       COALESCE(SUM(lt.totallinea), 0) AS total_ventas, "
                        "       ROUND(COALESCE(SUM(lt.totallinea), 0) / NULLIF(SUM(lt.cantidad), 0), 2) AS precio_medio "
                        "FROM lineasticket_nube lt "
                        "LEFT JOIN articulos a ON lt.cod = a.cod "
                        "LEFT JOIN familias fa ON a.familia = fa.id "
                        "%1 "
                        "GROUP BY lt.cod, lt.descripcion, fa.descripcion "
                        "ORDER BY total_ventas DESC %2").arg(where, limitClause);

  query.prepare(sql);
  query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
  query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
  if (idTienda > 0) query.bindValue(":idTienda", idTienda);
  if (idFamilia > 0) query.bindValue(":idFamilia", idFamilia);

  query.exec();
  if (query.lastError().isValid()) {
    qDebug() << "Error en estadisticasRankingProductosVentasNube:" << query.lastError().text();
  }
  return query;
}

/**
 * @brief Obtiene el ranking de productos por beneficio neto real y margen comercial en la nube.
 * @param desde Fecha de inicio ("yyyy-MM-dd").
 * @param hasta Fecha de fin ("yyyy-MM-dd").
 * @param idFamilia ID de familia (o <= 0 para todas).
 * @param limite Máximo de registros.
 * @param idTienda ID de tienda (o <= 0 para global).
 * @return QSqlQuery con (cod, descripcion, nombre_familia, cantidad_total, total_ventas, total_coste, beneficio, margen_pct).
 */
QSqlQuery baseDatos::estadisticasRankingProductosRentablesNube(const QDate &desde, const QDate &hasta,
                                                               int idFamilia, int limite, int idTienda) {
  QSqlDatabase db = obtenerConexionNube();
  if (!db.isValid() || !db.isOpen()) {
    return QSqlQuery();
  }
  QSqlQuery query(db);

  QString where = "WHERE lt.fecha BETWEEN :desde AND :hasta ";
  if (idTienda > 0) {
    where += "AND lt.id_tienda = :idTienda ";
  }
  if (idFamilia > 0) {
    where += "AND a.familia = :idFamilia ";
  }

  QString limitClause = (limite > 0) ? QString("LIMIT %1").arg(limite) : "";

  QString sql = QString("SELECT lt.cod, "
                        "       lt.descripcion, "
                        "       COALESCE(fa.descripcion, 'Sin Familia') AS nombre_familia, "
                        "       SUM(lt.cantidad) AS cantidad_total, "
                        "       COALESCE(SUM(lt.totallinea), 0) AS total_ventas, "
                        "       ROUND(SUM(lt.cantidad * COALESCE(a.precio_compra, 0)), 2) AS total_coste, "
                        "       ROUND(SUM(lt.totallinea - (lt.cantidad * COALESCE(a.precio_compra, 0))), 2) AS beneficio, "
                        "       ROUND(CASE WHEN SUM(lt.totallinea) > 0 THEN ((SUM(lt.totallinea - (lt.cantidad * COALESCE(a.precio_compra, 0)))) / SUM(lt.totallinea)) * 100 ELSE 0 END, 1) AS margen_pct "
                        "FROM lineasticket_nube lt "
                        "LEFT JOIN articulos a ON lt.cod = a.cod "
                        "LEFT JOIN familias fa ON a.familia = fa.id "
                        "%1 "
                        "GROUP BY lt.cod, lt.descripcion, fa.descripcion "
                        "ORDER BY beneficio DESC %2").arg(where, limitClause);

  query.prepare(sql);
  query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
  query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
  if (idTienda > 0) query.bindValue(":idTienda", idTienda);
  if (idFamilia > 0) query.bindValue(":idFamilia", idFamilia);

  query.exec();
  if (query.lastError().isValid()) {
    qDebug() << "Error en estadisticasRankingProductosRentablesNube:" << query.lastError().text();
  }
  return query;
}

/**
 * @brief Obtiene el desglose consolidado de ventas y beneficio por familia de productos en la nube.
 * @param desde Fecha de inicio ("yyyy-MM-dd").
 * @param hasta Fecha de fin ("yyyy-MM-dd").
 * @param idTienda ID de tienda (o <= 0 para global).
 * @return QSqlQuery con (id_familia, nombre_familia, unidades_vendidas, total_ventas, num_tickets, beneficio_familia).
 */
QSqlQuery baseDatos::estadisticasDesgloseFamiliasNube(const QDate &desde, const QDate &hasta, int idTienda) {
  QSqlDatabase db = obtenerConexionNube();
  if (!db.isValid() || !db.isOpen()) {
    return QSqlQuery();
  }
  QSqlQuery query(db);

  QString where = "WHERE lt.fecha BETWEEN :desde AND :hasta ";
  if (idTienda > 0) {
    where += "AND lt.id_tienda = :idTienda ";
  }

  QString sql = QString("SELECT COALESCE(fa.id, 0) AS id_familia, "
                        "       COALESCE(fa.descripcion, 'Sin Familia') AS nombre_familia, "
                        "       SUM(lt.cantidad) AS unidades_vendidas, "
                        "       COALESCE(SUM(lt.totallinea), 0) AS total_ventas, "
                        "       COUNT(DISTINCT lt.nticket) AS num_tickets, "
                        "       ROUND(SUM(lt.totallinea - (lt.cantidad * COALESCE(a.precio_compra, 0))), 2) AS beneficio_familia "
                        "FROM lineasticket_nube lt "
                        "LEFT JOIN articulos a ON lt.cod = a.cod "
                        "LEFT JOIN familias fa ON a.familia = fa.id "
                        "%1 "
                        "GROUP BY fa.id, fa.descripcion "
                        "ORDER BY total_ventas DESC").arg(where);

  query.prepare(sql);
  query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
  query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
  if (idTienda > 0) query.bindValue(":idTienda", idTienda);

  query.exec();
  if (query.lastError().isValid()) {
    qDebug() << "Error en estadisticasDesgloseFamiliasNube:" << query.lastError().text();
  }
  return query;
}

/**
 * @brief Obtiene los artículos que tienen stock positivo pero CERO ventas durante el período analizado.
 * @param desde Fecha de inicio ("yyyy-MM-dd").
 * @param hasta Fecha de fin ("yyyy-MM-dd").
 * @param idFamilia ID de familia (o <= 0 para todas).
 * @param limite Límite de registros.
 * @param idTienda ID de tienda (o <= 0 para global).
 * @return QSqlQuery con (cod, descripcion, familia, pvp, coste, stock_actual, valor_inmovilizado).
 */
QSqlQuery baseDatos::estadisticasProductosSinVentasNube(const QDate &desde, const QDate &hasta,
                                                        int idFamilia, int limite, int idTienda) {
  QSqlDatabase db = obtenerConexionNube();
  if (!db.isValid() || !db.isOpen()) {
    return QSqlQuery();
  }
  QSqlQuery query(db);

  QString filtroStock = (idTienda > 0) ? QString("WHERE id_tienda = %1").arg(idTienda) : "";
  QString filtroLtTienda = (idTienda > 0) ? QString("AND lt.id_tienda = %1").arg(idTienda) : "";
  QString filtroFamilia = (idFamilia > 0) ? QString("AND a.familia = %1").arg(idFamilia) : "";
  QString limitClause = (limite > 0) ? QString("LIMIT %1").arg(limite) : "";

  QString sql = QString("SELECT a.cod, a.descripcion, COALESCE(fa.descripcion, 'Sin Familia') AS familia, "
                        "       a.pvp, COALESCE(a.precio_compra, 0) AS coste, "
                        "       COALESCE(st.stock_total, 0) AS stock_actual, "
                        "       ROUND(COALESCE(st.stock_total, 0) * COALESCE(a.precio_compra, 0), 2) AS valor_inmovilizado "
                        "FROM articulos a "
                        "LEFT JOIN familias fa ON a.familia = fa.id "
                        "LEFT JOIN ( "
                        "  SELECT cod, SUM(cantidad) AS stock_total "
                        "  FROM stock_tiendas_nube "
                        "  %1 "
                        "  GROUP BY cod "
                        ") st ON a.cod = st.cod "
                        "WHERE st.stock_total > 0 %2 "
                        "  AND a.cod NOT IN ( "
                        "    SELECT DISTINCT lt.cod "
                        "    FROM lineasticket_nube lt "
                        "    WHERE lt.fecha BETWEEN :desde AND :hasta %3 "
                        "  ) "
                        "ORDER BY valor_inmovilizado DESC %4")
                    .arg(filtroStock, filtroFamilia, filtroLtTienda, limitClause);

  query.prepare(sql);
  query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
  query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));

  query.exec();
  if (query.lastError().isValid()) {
    qDebug() << "Error en estadisticasProductosSinVentasNube:" << query.lastError().text();
  }
  return query;
}

/**
 * @brief Obtiene el listado de artículos con stock físico que llevan más de N días sin ninguna venta.
 * @param diasSinVentas Antigüedad mínima en días sin registrar ventas (por defecto 90 días).
 * @param idFamilia ID de familia específica (o <= 0 para todas).
 * @param limite Límite máximo de filas.
 * @param idTienda ID de tienda (o <= 0 para global).
 * @return QSqlQuery con (cod, descripcion, nombre_familia, stock_actual, coste, pvp, capital_inmovilizado, valor_venta, fecha_ultima_venta, dias_sin_venta).
 */
QSqlQuery baseDatos::estadisticasStockMuertoNube(int diasSinVentas, int idFamilia, int limite, int idTienda) {
  QSqlDatabase db = obtenerConexionNube();
  if (!db.isValid() || !db.isOpen()) {
    return QSqlQuery();
  }
  QSqlQuery query(db);

  QString filtroStockTienda = (idTienda > 0) ? QString("WHERE id_tienda = %1").arg(idTienda) : "";
  QString filtroLtTienda = (idTienda > 0) ? QString("WHERE id_tienda = %1").arg(idTienda) : "";
  QString filtroFamilia = (idFamilia > 0) ? QString("AND a.familia = %1").arg(idFamilia) : "";
  QString limitClause = (limite > 0) ? QString("LIMIT %1").arg(limite) : "";

  QString sql = QString(
      "SELECT a.cod, "
      "       a.descripcion, "
      "       COALESCE(fa.descripcion, 'Sin Familia') AS nombre_familia, "
      "       st.stock_total AS stock_actual, "
      "       COALESCE(a.precio_compra, 0) AS coste, "
      "       COALESCE(a.pvp, 0) AS pvp, "
      "       ROUND(st.stock_total * COALESCE(a.precio_compra, 0), 2) AS capital_inmovilizado, "
      "       ROUND(st.stock_total * COALESCE(a.pvp, 0), 2) AS valor_venta, "
      "       ult.fecha_ultima_venta, "
      "       DATEDIFF(CURRENT_DATE, ult.fecha_ultima_venta) AS dias_sin_venta "
      "FROM articulos a "
      "JOIN ( "
      "  SELECT cod, SUM(cantidad) AS stock_total "
      "  FROM stock_tiendas_nube "
      "  %1 "
      "  GROUP BY cod "
      "  HAVING stock_total > 0 "
      ") st ON a.cod = st.cod "
      "LEFT JOIN familias fa ON a.familia = fa.id "
      "JOIN ( "
      "  SELECT cod, MAX(fecha) AS fecha_ultima_venta "
      "  FROM lineasticket_nube "
      "  %2 "
      "  GROUP BY cod "
      ") ult ON a.cod = ult.cod "
      "WHERE ult.fecha_ultima_venta <= DATE_SUB(CURRENT_DATE, INTERVAL :dias DAY) %3 "
      "ORDER BY capital_inmovilizado DESC %4"
  ).arg(filtroStockTienda, filtroLtTienda, filtroFamilia, limitClause);

  query.prepare(sql);
  query.bindValue(":dias", diasSinVentas);
  query.exec();
  if (query.lastError().isValid()) {
    qDebug() << "Error en estadisticasStockMuertoNube:" << query.lastError().text();
  }
  return query;
}

/**
 * @brief Obtiene el listado de artículos que tienen stock físico pero NUNCA se ha registrado una venta suya.
 * @param idFamilia ID de familia específica (o <= 0 para todas).
 * @param limite Límite máximo de filas.
 * @param idTienda ID de tienda (o <= 0 para global).
 * @return QSqlQuery con (cod, descripcion, nombre_familia, stock_actual, coste, pvp, capital_inmovilizado, valor_venta).
 */
QSqlQuery baseDatos::estadisticasStockNuncaVendidoNube(int idFamilia, int limite, int idTienda) {
  QSqlDatabase db = obtenerConexionNube();
  if (!db.isValid() || !db.isOpen()) {
    return QSqlQuery();
  }
  QSqlQuery query(db);

  QString filtroStockTienda = (idTienda > 0) ? QString("WHERE id_tienda = %1").arg(idTienda) : "";
  QString filtroLtTienda = (idTienda > 0) ? QString("WHERE id_tienda = %1").arg(idTienda) : "";
  QString filtroFamilia = (idFamilia > 0) ? QString("AND a.familia = %1").arg(idFamilia) : "";
  QString limitClause = (limite > 0) ? QString("LIMIT %1").arg(limite) : "";

  QString sql = QString(
      "SELECT a.cod, "
      "       a.descripcion, "
      "       COALESCE(fa.descripcion, 'Sin Familia') AS nombre_familia, "
      "       st.stock_total AS stock_actual, "
      "       COALESCE(a.precio_compra, 0) AS coste, "
      "       COALESCE(a.pvp, 0) AS pvp, "
      "       ROUND(st.stock_total * COALESCE(a.precio_compra, 0), 2) AS capital_inmovilizado, "
      "       ROUND(st.stock_total * COALESCE(a.pvp, 0), 2) AS valor_venta "
      "FROM articulos a "
      "JOIN ( "
      "  SELECT cod, SUM(cantidad) AS stock_total "
      "  FROM stock_tiendas_nube "
      "  %1 "
      "  GROUP BY cod "
      "  HAVING stock_total > 0 "
      ") st ON a.cod = st.cod "
      "LEFT JOIN familias fa ON a.familia = fa.id "
      "LEFT JOIN ( "
      "  SELECT DISTINCT cod "
      "  FROM lineasticket_nube "
      "  %2 "
      ") vend ON a.cod = vend.cod "
      "WHERE vend.cod IS NULL %3 "
      "ORDER BY capital_inmovilizado DESC %4"
  ).arg(filtroStockTienda, filtroLtTienda, filtroFamilia, limitClause);

  query.prepare(sql);
  query.exec();
  if (query.lastError().isValid()) {
    qDebug() << "Error en estadisticasStockNuncaVendidoNube:" << query.lastError().text();
  }
  return query;
}

/**
 * @brief Obtiene el resumen de capital inmovilizado agrupado por familias de productos.
 * @param diasSinVentas Antigüedad mínima en días sin ventas.
 * @param idTienda ID de tienda (o <= 0 para global).
 * @return QSqlQuery con (id_familia, nombre_familia, articulos_afectados, unidades_inmovilizadas, capital_inmovilizado, valor_venta_potencial).
 */
QSqlQuery baseDatos::estadisticasInmovilizadoPorFamiliaNube(int diasSinVentas, int idTienda) {
  QSqlDatabase db = obtenerConexionNube();
  if (!db.isValid() || !db.isOpen()) {
    return QSqlQuery();
  }
  QSqlQuery query(db);

  QString filtroStockTienda = (idTienda > 0) ? QString("WHERE id_tienda = %1").arg(idTienda) : "";
  QString filtroLtTienda = (idTienda > 0) ? QString("WHERE id_tienda = %1").arg(idTienda) : "";

  QString sql = QString(
      "SELECT COALESCE(fa.id, 0) AS id_familia, "
      "       COALESCE(fa.descripcion, 'Sin Familia') AS nombre_familia, "
      "       COUNT(DISTINCT a.cod) AS articulos_afectados, "
      "       SUM(st.stock_total) AS unidades_inmovilizadas, "
      "       ROUND(SUM(st.stock_total * COALESCE(a.precio_compra, 0)), 2) AS capital_inmovilizado, "
      "       ROUND(SUM(st.stock_total * COALESCE(a.pvp, 0)), 2) AS valor_venta_potencial "
      "FROM articulos a "
      "JOIN ( "
      "  SELECT cod, SUM(cantidad) AS stock_total "
      "  FROM stock_tiendas_nube "
      "  %1 "
      "  GROUP BY cod "
      "  HAVING stock_total > 0 "
      ") st ON a.cod = st.cod "
      "LEFT JOIN familias fa ON a.familia = fa.id "
      "JOIN ( "
      "  SELECT cod, MAX(fecha) AS fecha_ultima_venta "
      "  FROM lineasticket_nube "
      "  %2 "
      "  GROUP BY cod "
      ") ult ON a.cod = ult.cod "
      "WHERE ult.fecha_ultima_venta <= DATE_SUB(CURRENT_DATE, INTERVAL :dias DAY) "
      "GROUP BY fa.id, fa.descripcion "
      "ORDER BY capital_inmovilizado DESC"
  ).arg(filtroStockTienda, filtroLtTienda);

  query.prepare(sql);
  query.bindValue(":dias", diasSinVentas);
  query.exec();
  if (query.lastError().isValid()) {
    qDebug() << "Error en estadisticasInmovilizadoPorFamiliaNube:" << query.lastError().text();
  }
  return query;
}

/**
 * @brief Obtiene el ranking de clientes por volumen de compra y fidelización en la nube.
 * @param desde Fecha de inicio ("yyyy-MM-dd").
 * @param hasta Fecha de fin ("yyyy-MM-dd").
 * @param soloRegistrados Si es true, excluye clientes anónimos/mostrador (idCliente <= 1).
 * @param limite Límite máximo de filas.
 * @param idTienda ID de tienda (o <= 0 para global).
 * @return QSqlQuery con (id_cliente, nombre_completo, telefono, localidad, mail, total_compras, num_tickets, ticket_medio, ultima_compra, dias_inactivo).
 */
QSqlQuery baseDatos::estadisticasRankingClientesNube(const QDate &desde, const QDate &hasta,
                                                     bool soloRegistrados, int limite, int idTienda) {
  QSqlDatabase db = obtenerConexionNube();
  if (!db.isValid() || !db.isOpen()) {
    return QSqlQuery();
  }
  QSqlQuery query(db);

  QString where = "WHERE t.fecha BETWEEN :desde AND :hasta ";
  if (idTienda > 0) {
    where += "AND t.id_tienda = :idTienda ";
  }
  if (soloRegistrados) {
    where += "AND t.cliente > 1 ";
  }

  QString limitClause = (limite > 0) ? QString("LIMIT %1").arg(limite) : "";

  QString sql = QString(
      "SELECT t.cliente AS id_cliente, "
      "       COALESCE(NULLIF(TRIM(CONCAT(c.nombre, ' ', COALESCE(c.apellidos, ''))), ''), 'Cliente Mostrador / Anónimo') AS nombre_completo, "
      "       COALESCE(c.telefono, '') AS telefono, "
      "       COALESCE(c.localidad, '') AS localidad, "
      "       COALESCE(c.mail, '') AS mail, "
      "       COALESCE(SUM(t.total), 0) AS total_compras, "
      "       COUNT(DISTINCT t.ticket) AS num_tickets, "
      "       ROUND(COALESCE(SUM(t.total), 0) / NULLIF(COUNT(DISTINCT t.ticket), 0), 2) AS ticket_medio, "
      "       MAX(t.fecha) AS ultima_compra, "
      "       DATEDIFF(CURRENT_DATE, MAX(t.fecha)) AS dias_inactivo "
      "FROM tickets_nube t "
      "LEFT JOIN clientes c ON t.cliente = c.idCliente "
      "%1 "
      "GROUP BY t.cliente, c.nombre, c.apellidos, c.telefono, c.localidad, c.mail "
      "ORDER BY total_compras DESC %2"
  ).arg(where, limitClause);

  query.prepare(sql);
  query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
  query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
  if (idTienda > 0) query.bindValue(":idTienda", idTienda);

  query.exec();
  if (query.lastError().isValid()) {
    qDebug() << "Error en estadisticasRankingClientesNube:" << query.lastError().text();
  }
  return query;
}

/**
 * @brief Obtiene las métricas de frecuencia y recurrencia de visitas de clientes fidelizados.
 * @param desde Fecha de inicio ("yyyy-MM-dd").
 * @param hasta Fecha de fin ("yyyy-MM-dd").
 * @param limite Límite máximo de filas.
 * @param idTienda ID de tienda (o <= 0 para global).
 * @return QSqlQuery con (id_cliente, nombre_completo, telefono, total_visitas, total_compras, ticket_medio, primera_compra, ultima_compra, dias_entre_visitas).
 */
QSqlQuery baseDatos::estadisticasRecurrenciaClientesNube(const QDate &desde, const QDate &hasta,
                                                         int limite, int idTienda) {
  QSqlDatabase db = obtenerConexionNube();
  if (!db.isValid() || !db.isOpen()) {
    return QSqlQuery();
  }
  QSqlQuery query(db);

  QString where = "WHERE t.fecha BETWEEN :desde AND :hasta AND t.cliente > 1 ";
  if (idTienda > 0) {
    where += "AND t.id_tienda = :idTienda ";
  }

  QString limitClause = (limite > 0) ? QString("LIMIT %1").arg(limite) : "";

  QString sql = QString(
      "SELECT t.cliente AS id_cliente, "
      "       COALESCE(NULLIF(TRIM(CONCAT(c.nombre, ' ', COALESCE(c.apellidos, ''))), ''), 'Cliente Desconocido') AS nombre_completo, "
      "       COALESCE(c.telefono, '') AS telefono, "
      "       COUNT(DISTINCT t.ticket) AS total_visitas, "
      "       COALESCE(SUM(t.total), 0) AS total_compras, "
      "       ROUND(COALESCE(SUM(t.total), 0) / NULLIF(COUNT(DISTINCT t.ticket), 0), 2) AS ticket_medio, "
      "       MIN(t.fecha) AS primera_compra, "
      "       MAX(t.fecha) AS ultima_compra, "
      "       ROUND(DATEDIFF(MAX(t.fecha), MIN(t.fecha)) / NULLIF(COUNT(DISTINCT t.ticket) - 1, 0), 1) AS dias_entre_visitas "
      "FROM tickets_nube t "
      "JOIN clientes c ON t.cliente = c.idCliente "
      "%1 "
      "GROUP BY t.cliente, c.nombre, c.apellidos, c.telefono "
      "HAVING total_visitas >= 2 "
      "ORDER BY total_visitas DESC, total_compras DESC %2"
  ).arg(where, limitClause);

  query.prepare(sql);
  query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
  query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
  if (idTienda > 0) query.bindValue(":idTienda", idTienda);

  query.exec();
  if (query.lastError().isValid()) {
    qDebug() << "Error en estadisticasRecurrenciaClientesNube:" << query.lastError().text();
  }
  return query;
}

/**
 * @brief Identifica clientes fidelizados históricos que llevan más de N días sin realizar ninguna compra (riesgo de fuga).
 * @param diasInactividad Umbral mínimo de días de inactividad (por defecto 60).
 * @param limite Límite máximo de filas.
 * @param idTienda ID de tienda (o <= 0 para global).
 * @return QSqlQuery con (id_cliente, nombre_completo, telefono, mail, localidad, total_tickets_historicos, total_historico, ultima_compra, dias_inactivo).
 */
QSqlQuery baseDatos::estadisticasClientesEnRiesgoNube(int diasInactividad, int limite, int idTienda) {
  QSqlDatabase db = obtenerConexionNube();
  if (!db.isValid() || !db.isOpen()) {
    return QSqlQuery();
  }
  QSqlQuery query(db);

  QString where = "WHERE c.idCliente > 1 ";
  if (idTienda > 0) {
    where += QString("AND t.id_tienda = %1 ").arg(idTienda);
  }

  QString limitClause = (limite > 0) ? QString("LIMIT %1").arg(limite) : "";

  QString sql = QString(
      "SELECT c.idCliente AS id_cliente, "
      "       COALESCE(NULLIF(TRIM(CONCAT(c.nombre, ' ', COALESCE(c.apellidos, ''))), ''), 'Cliente Sin Nombre') AS nombre_completo, "
      "       COALESCE(c.telefono, '') AS telefono, "
      "       COALESCE(c.mail, '') AS mail, "
      "       COALESCE(c.localidad, '') AS localidad, "
      "       COUNT(DISTINCT t.ticket) AS total_tickets_historicos, "
      "       COALESCE(SUM(t.total), 0) AS total_historico, "
      "       MAX(t.fecha) AS ultima_compra, "
      "       DATEDIFF(CURRENT_DATE, MAX(t.fecha)) AS dias_inactivo "
      "FROM clientes c "
      "JOIN tickets_nube t ON c.idCliente = t.cliente "
      "%1 "
      "GROUP BY c.idCliente, c.nombre, c.apellidos, c.telefono, c.mail, c.localidad "
      "HAVING MAX(t.fecha) <= DATE_SUB(CURRENT_DATE, INTERVAL :dias DAY) "
      "ORDER BY total_historico DESC %2"
  ).arg(where, limitClause);

  query.prepare(sql);
  query.bindValue(":dias", diasInactividad);
  query.exec();
  if (query.lastError().isValid()) {
    qDebug() << "Error en estadisticasClientesEnRiesgoNube:" << query.lastError().text();
  }
  return query;
}

/**
 * @brief Agrupa las ventas y el volumen de clientes por localidad o municipio geográfico.
 * @param desde Fecha de inicio ("yyyy-MM-dd").
 * @param hasta Fecha de fin ("yyyy-MM-dd").
 * @param idTienda ID de tienda (o <= 0 para global).
 * @return QSqlQuery con (localidad, total_clientes, total_tickets, total_ventas, ticket_medio).
 */
QSqlQuery baseDatos::estadisticasClientesPorLocalidadNube(const QDate &desde, const QDate &hasta, int idTienda) {
  QSqlDatabase db = obtenerConexionNube();
  if (!db.isValid() || !db.isOpen()) {
    return QSqlQuery();
  }
  QSqlQuery query(db);

  QString where = "WHERE t.fecha BETWEEN :desde AND :hasta ";
  if (idTienda > 0) {
    where += "AND t.id_tienda = :idTienda ";
  }

  QString sql = QString(
      "SELECT COALESCE(NULLIF(TRIM(c.localidad), ''), 'Sin Localidad / Mostrador') AS localidad, "
      "       COUNT(DISTINCT c.idCliente) AS total_clientes, "
      "       COUNT(DISTINCT t.ticket) AS total_tickets, "
      "       COALESCE(SUM(t.total), 0) AS total_ventas, "
      "       ROUND(COALESCE(SUM(t.total), 0) / NULLIF(COUNT(DISTINCT t.ticket), 0), 2) AS ticket_medio "
      "FROM tickets_nube t "
      "LEFT JOIN clientes c ON t.cliente = c.idCliente "
      "%1 "
      "GROUP BY localidad "
      "ORDER BY total_ventas DESC"
  ).arg(where);

  query.prepare(sql);
  query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
  query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
  if (idTienda > 0) query.bindValue(":idTienda", idTienda);

  query.exec();
  if (query.lastError().isValid()) {
    qDebug() << "Error en estadisticasClientesPorLocalidadNube:" << query.lastError().text();
  }
  return query;
}

/**
 * @brief Obtiene el ranking de productos con mayores mermas, roturas o salidas en la nube.
 * @param desde Fecha de inicio ("yyyy-MM-dd").
 * @param hasta Fecha de fin ("yyyy-MM-dd").
 * @param idFamilia ID de familia específica (o <= 0 para todas).
 * @param tipoMerma 0: Todas las mermas (Caducidad + Rotura), 1: Solo Caducados, 2: Solo Rotura / Merma.
 * @param limite Límite de filas.
 * @param idTienda ID de tienda (o <= 0 para global).
 * @return QSqlQuery con (cod, descripcion, nombre_familia, motivo_grupo, unidades_mermadas, coste_unitario, pvp_unitario, coste_total_perdida, pvp_total_perdida, ultima_fecha).
 */
QSqlQuery baseDatos::estadisticasRankingMermasNube(const QDate &desde, const QDate &hasta,
                                                   int idFamilia, int tipoMerma, int limite, int idTienda) {
  QSqlDatabase db = obtenerConexionNube();
  if (!db.isValid() || !db.isOpen()) {
    db = QSqlDatabase::database(conf->getConexionLocal());
  }
  if (!db.isValid() || !db.isOpen()) {
    return QSqlQuery();
  }
  bool esNube = (db.connectionName() == SyncManager::CONEXION_NUBE);
  QString tablaH = esNube ? "historico_stock_nube" : "historico_stock";

  QString where = "WHERE DATE(h.fecha_hora) BETWEEN :desde AND :hasta AND ABS(h.stock_new - h.stock_ant) > 0 ";
  if (esNube && idTienda > 0) {
    where += "AND h.id_tienda = :idTienda ";
  }
  if (idFamilia > 0) {
    where += "AND a.familia = :idFamilia ";
  }
  if (tipoMerma == 1) {
    where += "AND (h.motivo IN ('Cadicidad', 'Caducidad') OR h.motivo LIKE '%cad%') ";
  } else if (tipoMerma == 2) {
    where += "AND (h.motivo LIKE '%rotura%' OR h.motivo LIKE '%merma%') ";
  } else {
    where += "AND (h.motivo IN ('Cadicidad', 'Caducidad', 'Rotura / Merma') OR h.motivo LIKE '%cad%' OR h.motivo LIKE '%merma%' OR h.motivo LIKE '%rotura%') ";
  }

  QString limitClause = (limite > 0) ? QString("LIMIT %1").arg(limite) : "";

  QString sql = QString(
      "SELECT h.ean AS cod, "
      "       COALESCE(NULLIF(TRIM(a.descripcion), ''), 'Artículo Desconocido') AS descripcion, "
      "       COALESCE(fa.descripcion, 'Sin Familia') AS nombre_familia, "
      "       CASE "
      "         WHEN h.motivo IN ('Cadicidad', 'Caducidad') OR h.motivo LIKE '%cad%' THEN 'Caducidad' "
      "         WHEN h.motivo LIKE '%rotura%' OR h.motivo LIKE '%merma%' THEN 'Rotura / Merma' "
      "         ELSE h.motivo "
      "       END AS motivo_grupo, "
      "       SUM(ABS(h.stock_new - h.stock_ant)) AS unidades_mermadas, "
      "       COALESCE(a.precio_compra, 0) AS coste_unitario, "
      "       COALESCE(a.pvp, 0) AS pvp_unitario, "
      "       ROUND(SUM(ABS(h.stock_new - h.stock_ant) * COALESCE(a.precio_compra, 0)), 2) AS coste_total_perdida, "
      "       ROUND(SUM(ABS(h.stock_new - h.stock_ant) * COALESCE(a.pvp, 0)), 2) AS pvp_total_perdida, "
      "       MAX(DATE(h.fecha_hora)) AS ultima_fecha "
      "FROM %1 h "
      "LEFT JOIN articulos a ON h.ean = a.cod "
      "LEFT JOIN familias fa ON a.familia = fa.id "
      "%2 "
      "GROUP BY h.ean, a.descripcion, fa.descripcion, motivo_grupo, a.precio_compra, a.pvp "
      "ORDER BY coste_total_perdida DESC %3"
  ).arg(tablaH, where, limitClause);

  QSqlQuery query(db);
  query.prepare(sql);
  query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
  query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
  if (esNube && idTienda > 0) query.bindValue(":idTienda", idTienda);
  if (idFamilia > 0) query.bindValue(":idFamilia", idFamilia);

  query.exec();
  if (query.lastError().isValid()) {
    qDebug() << "Error en estadisticasRankingMermasNube:" << query.lastError().text();
  }
  return query;
}

/**
 * @brief Agrupa el coste de las mermas y desperdicios según el motivo (Caducidad vs Rotura / Merma).
 * @param desde Fecha de inicio ("yyyy-MM-dd").
 * @param hasta Fecha de fin ("yyyy-MM-dd").
 * @param idTienda ID de tienda (o <= 0 para global).
 * @return QSqlQuery con (motivo, registros, unidades_totales, coste_total, pvp_total).
 */
QSqlQuery baseDatos::estadisticasMermasPorMotivoNube(const QDate &desde, const QDate &hasta, int idTienda) {
  QSqlDatabase db = obtenerConexionNube();
  if (!db.isValid() || !db.isOpen()) {
    db = QSqlDatabase::database(conf->getConexionLocal());
  }
  if (!db.isValid() || !db.isOpen()) {
    return QSqlQuery();
  }
  bool esNube = (db.connectionName() == SyncManager::CONEXION_NUBE);
  QString tablaH = esNube ? "historico_stock_nube" : "historico_stock";

  QString where = "WHERE DATE(h.fecha_hora) BETWEEN :desde AND :hasta AND ABS(h.stock_new - h.stock_ant) > 0 "
                  "AND (h.motivo IN ('Cadicidad', 'Caducidad', 'Rotura / Merma') OR h.motivo LIKE '%cad%' OR h.motivo LIKE '%merma%' OR h.motivo LIKE '%rotura%') ";
  if (esNube && idTienda > 0) {
    where += "AND h.id_tienda = :idTienda ";
  }

  QString sql = QString(
      "SELECT CASE "
      "         WHEN h.motivo IN ('Cadicidad', 'Caducidad') OR h.motivo LIKE '%cad%' THEN 'Caducidad' "
      "         WHEN h.motivo LIKE '%rotura%' OR h.motivo LIKE '%merma%' THEN 'Rotura / Merma' "
      "         ELSE h.motivo "
      "       END AS motivo, "
      "       COUNT(*) AS registros, "
      "       SUM(ABS(h.stock_new - h.stock_ant)) AS unidades_totales, "
      "       ROUND(SUM(ABS(h.stock_new - h.stock_ant) * COALESCE(a.precio_compra, 0)), 2) AS coste_total, "
      "       ROUND(SUM(ABS(h.stock_new - h.stock_ant) * COALESCE(a.pvp, 0)), 2) AS pvp_total "
      "FROM %1 h "
      "LEFT JOIN articulos a ON h.ean = a.cod "
      "%2 "
      "GROUP BY motivo "
      "ORDER BY coste_total DESC"
  ).arg(tablaH, where);

  QSqlQuery query(db);
  query.prepare(sql);
  query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
  query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
  if (esNube && idTienda > 0) query.bindValue(":idTienda", idTienda);

  query.exec();
  if (query.lastError().isValid()) {
    qDebug() << "Error en estadisticasMermasPorMotivoNube:" << query.lastError().text();
  }
  return query;
}

/**
 * @brief Compara el impacto de mermas y caducidades entre las distintas tiendas de la cadena.
 * @param desde Fecha de inicio ("yyyy-MM-dd").
 * @param hasta Fecha de fin ("yyyy-MM-dd").
 * @return QSqlQuery con (id_tienda, nombre_tienda, total_registros, unidades_mermadas, coste_total_perdida, pvp_total_perdida).
 */
QSqlQuery baseDatos::estadisticasMermasPorTiendaNube(const QDate &desde, const QDate &hasta) {
  QSqlDatabase db = obtenerConexionNube();
  if (!db.isValid() || !db.isOpen()) {
    return QSqlQuery();
  }
  QSqlQuery query(db);

  QString sql =
      "SELECT t.id AS id_tienda, "
      "       COALESCE(t.nombre, CONCAT('Tienda ', h.id_tienda)) AS nombre_tienda, "
      "       COUNT(DISTINCT h.id_local) AS registros, "
      "       COUNT(DISTINCT h.id_local) AS total_registros, "
      "       SUM(ABS(h.stock_new - h.stock_ant)) AS unidades_totales, "
      "       SUM(ABS(h.stock_new - h.stock_ant)) AS unidades_mermadas, "
      "       ROUND(SUM(ABS(h.stock_new - h.stock_ant) * COALESCE(a.precio_compra, 0)), 2) AS coste_total, "
      "       ROUND(SUM(ABS(h.stock_new - h.stock_ant) * COALESCE(a.precio_compra, 0)), 2) AS coste_total_perdida, "
      "       ROUND(SUM(ABS(h.stock_new - h.stock_ant) * COALESCE(a.pvp, 0)), 2) AS pvp_total, "
      "       ROUND(SUM(ABS(h.stock_new - h.stock_ant) * COALESCE(a.pvp, 0)), 2) AS pvp_total_perdida "
      "FROM historico_stock_nube h "
      "LEFT JOIN tiendas t ON h.id_tienda = t.id "
      "LEFT JOIN articulos a ON h.ean = a.cod "
      "WHERE DATE(h.fecha_hora) BETWEEN :desde AND :hasta AND ABS(h.stock_new - h.stock_ant) > 0 "
      "  AND (h.motivo IN ('Cadicidad', 'Caducidad', 'Rotura / Merma') OR h.motivo LIKE '%cad%' OR h.motivo LIKE '%merma%' OR h.motivo LIKE '%rotura%') "
      "GROUP BY h.id_tienda, t.id, t.nombre "
      "ORDER BY coste_total DESC";

  query.prepare(sql);
  query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
  query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));

  query.exec();
  if (query.lastError().isValid()) {
    qDebug() << "Error en estadisticasMermasPorTiendaNube:" << query.lastError().text();
  }
  return query;
}

/**
 * @brief Agrupa el impacto de mermas y desperdicios por familia de productos.
 * @param desde Fecha de inicio ("yyyy-MM-dd").
 * @param hasta Fecha de fin ("yyyy-MM-dd").
 * @param idTienda ID de tienda (o <= 0 para global).
 * @return QSqlQuery con (id_familia, nombre_familia, articulos_afectados, unidades_totales, coste_total, pvp_total).
 */
QSqlQuery baseDatos::estadisticasMermasPorFamiliaNube(const QDate &desde, const QDate &hasta, int idTienda) {
  QSqlDatabase db = obtenerConexionNube();
  if (!db.isValid() || !db.isOpen()) {
    db = QSqlDatabase::database(conf->getConexionLocal());
  }
  if (!db.isValid() || !db.isOpen()) {
    return QSqlQuery();
  }
  bool esNube = (db.connectionName() == SyncManager::CONEXION_NUBE);
  QString tablaH = esNube ? "historico_stock_nube" : "historico_stock";

  QString where = "WHERE DATE(h.fecha_hora) BETWEEN :desde AND :hasta AND ABS(h.stock_new - h.stock_ant) > 0 "
                  "AND (h.motivo IN ('Cadicidad', 'Caducidad', 'Rotura / Merma') OR h.motivo LIKE '%cad%' OR h.motivo LIKE '%merma%' OR h.motivo LIKE '%rotura%') ";
  if (esNube && idTienda > 0) {
    where += "AND h.id_tienda = :idTienda ";
  }

  QString sql = QString(
      "SELECT fa.id AS id_familia, "
      "       COALESCE(fa.descripcion, 'Sin Familia') AS nombre_familia, "
      "       COUNT(DISTINCT h.ean) AS articulos_afectados, "
      "       SUM(ABS(h.stock_new - h.stock_ant)) AS unidades_totales, "
      "       ROUND(SUM(ABS(h.stock_new - h.stock_ant) * COALESCE(a.precio_compra, 0)), 2) AS coste_total, "
      "       ROUND(SUM(ABS(h.stock_new - h.stock_ant) * COALESCE(a.pvp, 0)), 2) AS pvp_total "
      "FROM %1 h "
      "LEFT JOIN articulos a ON h.ean = a.cod "
      "LEFT JOIN familias fa ON a.familia = fa.id "
      "%2 "
      "GROUP BY fa.id, fa.descripcion "
      "ORDER BY coste_total DESC"
  ).arg(tablaH, where);

  QSqlQuery query(db);
  query.prepare(sql);
  query.bindValue(":desde", desde.toString("yyyy-MM-dd"));
  query.bindValue(":hasta", hasta.toString("yyyy-MM-dd"));
  if (esNube && idTienda > 0) query.bindValue(":idTienda", idTienda);

  query.exec();
  if (query.lastError().isValid()) {
    qDebug() << "Error en estadisticasMermasPorFamiliaNube:" << query.lastError().text();
  }
  return query;
}


// ─────────────────────────────────────────────────────────────────────────────
// Consolidación de Ventas, Compras y Arqueos en la NUBE (nubeCervantes)
// ─────────────────────────────────────────────────────────────────────────────

/**
 * @brief Crea las tablas consolidadas en la BD de la nube si no existen.
 */
bool baseDatos::inicializarEsquemaNube() {
  if (!QSqlDatabase::contains(SyncManager::CONEXION_NUBE) ||
      !QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen()) {
    return false;
  }

  QSqlDatabase dbNube = QSqlDatabase::database(SyncManager::CONEXION_NUBE);
  QSqlQuery q(dbNube);

  // 1. Tickets nube
  q.exec("CREATE TABLE IF NOT EXISTS `tickets_nube` ("
         "  `id_tienda` INT NOT NULL,"
         "  `ticket` INT UNSIGNED NOT NULL,"
         "  `usuario` INT NOT NULL DEFAULT 1,"
         "  `cliente` INT NOT NULL DEFAULT 1,"
         "  `fecha` DATE NOT NULL,"
         "  `hora` TIME NOT NULL,"
         "  `base` DECIMAL(10,2) NOT NULL DEFAULT 0.00,"
         "  `iva` DECIMAL(10,2) NOT NULL DEFAULT 0.00,"
         "  `descuento` DECIMAL(10,2) NOT NULL DEFAULT 0.00,"
         "  `total` DECIMAL(10,2) NOT NULL DEFAULT 0.00,"
         "  `fpago` TINYINT UNSIGNED NOT NULL DEFAULT 0,"
         "  `cobrado` TINYINT(1) NULL,"
         "  `entrega` DECIMAL(10,2) NULL,"
         "  `cambio` DECIMAL(10,2) NULL,"
         "  `updated_at` TIMESTAMP DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,"
         "  PRIMARY KEY (`id_tienda`, `ticket`),"
         "  INDEX `idx_fecha` (`fecha`),"
         "  INDEX `idx_tienda_fecha` (`id_tienda`, `fecha`),"
         "  INDEX `idx_cliente` (`cliente`),"
         "  INDEX `idx_cliente_fecha` (`cliente`, `fecha`)"
         ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4");
  q.exec("CREATE INDEX IF NOT EXISTS `idx_cliente_fecha` ON `tickets_nube` (`cliente`, `fecha`)");

  // 1b. Tickets serie B (ventas especiales) nube
  q.exec("CREATE TABLE IF NOT EXISTS `ticketss_nube` ("
         "  `id_tienda` INT NOT NULL,"
         "  `ticket` INT UNSIGNED NOT NULL,"
         "  `usuario` INT NOT NULL DEFAULT 1,"
         "  `cliente` INT NOT NULL DEFAULT 1,"
         "  `fecha` DATE NOT NULL,"
         "  `hora` TIME NOT NULL,"
         "  `base` DECIMAL(10,2) NOT NULL DEFAULT 0.00,"
         "  `iva` DECIMAL(10,2) NOT NULL DEFAULT 0.00,"
         "  `descuento` DECIMAL(10,2) NOT NULL DEFAULT 0.00,"
         "  `total` DECIMAL(10,2) NOT NULL DEFAULT 0.00,"
         "  `fpago` TINYINT UNSIGNED NOT NULL DEFAULT 0,"
         "  `cobrado` TINYINT(1) NULL,"
         "  `entrega` DECIMAL(10,2) NULL,"
         "  `cambio` DECIMAL(10,2) NULL,"
         "  `updated_at` TIMESTAMP DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,"
         "  PRIMARY KEY (`id_tienda`, `ticket`),"
         "  INDEX `idx_fecha` (`fecha`),"
         "  INDEX `idx_tienda_fecha` (`id_tienda`, `fecha`),"
         "  INDEX `idx_cliente` (`cliente`),"
         "  INDEX `idx_cliente_fecha` (`cliente`, `fecha`)"
         ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4");
  q.exec("CREATE INDEX IF NOT EXISTS `idx_cliente_fecha` ON `ticketss_nube` (`cliente`, `fecha`)");
  q.exec("ALTER TABLE `ticketss_nube` CONVERT TO CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci");

  // 2. Líneas de ticket nube
  q.exec("CREATE TABLE IF NOT EXISTS `lineasticket_nube` ("
         "  `id_tienda` INT NOT NULL,"
         "  `id_local` INT NOT NULL,"
         "  `nticket` CHAR(11) NOT NULL,"
         "  `cod` VARCHAR(20) NOT NULL,"
         "  `descripcion` CHAR(50) NULL,"
         "  `cantidad` INT NOT NULL DEFAULT 1,"
         "  `iva` DECIMAL(10,2) NOT NULL DEFAULT 0.00,"
         "  `precio` DECIMAL(10,2) NOT NULL DEFAULT 0.00,"
         "  `descuento` DECIMAL(10,2) NOT NULL DEFAULT 0.00,"
         "  `totallinea` DECIMAL(10,2) NOT NULL DEFAULT 0.00,"
         "  `fecha` DATE NOT NULL,"
         "  `hora` TIME NOT NULL,"
         "  `updated_at` TIMESTAMP DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,"
         "  PRIMARY KEY (`id_tienda`, `id_local`),"
         "  INDEX `idx_tienda_ticket` (`id_tienda`, `nticket`),"
         "  INDEX `idx_cod` (`cod`),"
         "  INDEX `idx_fecha` (`fecha`)"
         ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4");

  // 3. Arqueos nube
  q.exec("CREATE TABLE IF NOT EXISTS `arqueos_nube` ("
         "  `id_tienda` INT NOT NULL,"
         "  `id_local` INT NOT NULL,"
         "  `fecha` DATE NULL,"
         "  `hora` TIME NOT NULL DEFAULT '00:00:00',"
         "  `ventasEfectivo` DOUBLE NULL,"
         "  `ventasTarjeta` DOUBLE NULL,"
         "  `entradas` DOUBLE NULL,"
         "  `efectivoReal` DOUBLE NULL,"
         "  `descuadre` DOUBLE NULL,"
         "  `efectivoContado` DOUBLE NULL DEFAULT 0,"
         "  `usuario` VARCHAR(50) NULL DEFAULT '',"
         "  `updated_at` TIMESTAMP DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,"
         "  PRIMARY KEY (`id_tienda`, `id_local`),"
         "  INDEX `idx_fecha` (`fecha`),"
         "  INDEX `idx_tienda_fecha` (`id_tienda`, `fecha`)"
         ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4");

  // 4. Pedidos nube
  q.exec("CREATE TABLE IF NOT EXISTS `pedidos_nube` ("
         "  `id_tienda` INT NOT NULL,"
         "  `id_local` INT NOT NULL,"
         "  `idProveedor` INT NOT NULL,"
         "  `npedido` CHAR(50) NOT NULL,"
         "  `fechaPedido` DATE NOT NULL,"
         "  `nLineas` INT NOT NULL DEFAULT 0,"
         "  `nArticulos` INT NOT NULL DEFAULT 0,"
         "  `descuento` DECIMAL(10,2) NOT NULL DEFAULT 0.00,"
         "  `totalbase` DECIMAL(10,2) NOT NULL DEFAULT 0.00,"
         "  `totaliva` DECIMAL(10,2) NOT NULL DEFAULT 0.00,"
         "  `totalre` DECIMAL(10,2) NOT NULL DEFAULT 0.00,"
         "  `total` DECIMAL(10,2) NOT NULL DEFAULT 0.00,"
         "  `nFactura` CHAR(50) NULL,"
         "  `notas` MEDIUMTEXT NULL,"
         "  `updated_at` TIMESTAMP DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,"
         "  PRIMARY KEY (`id_tienda`, `id_local`),"
         "  INDEX `idx_proveedor` (`idProveedor`),"
         "  INDEX `idx_fecha_ped` (`fechaPedido`)"
         ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4");

  // 5. Líneas de pedido nube
  q.exec("CREATE TABLE IF NOT EXISTS `lineaspedido_nube` ("
         "  `id_tienda` INT NOT NULL,"
         "  `id_local` INT NOT NULL,"
         "  `nDocumento` CHAR(50) NOT NULL,"
         "  `idProveedor` INT NOT NULL,"
         "  `cod` VARCHAR(20) NOT NULL,"
         "  `descripcion` CHAR(50) NULL,"
         "  `cantidad` INT NOT NULL DEFAULT 1,"
         "  `bonificacion` INT NOT NULL DEFAULT 0,"
         "  `lote` CHAR(13) NULL,"
         "  `fc` DATE NULL,"
         "  `costo` DOUBLE NULL,"
         "  `descuento1` DOUBLE NULL,"
         "  `base` DOUBLE NULL,"
         "  `tipoIva` DOUBLE NOT NULL DEFAULT 0,"
         "  `totalbase` DOUBLE NULL,"
         "  `iva` DOUBLE NULL,"
         "  `re` DOUBLE NULL,"
         "  `pvp` DOUBLE NULL,"
         "  `updated_at` TIMESTAMP DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,"
         "  PRIMARY KEY (`id_tienda`, `id_local`),"
         "  INDEX `idx_tienda_doc` (`id_tienda`, `nDocumento`),"
         "  INDEX `idx_cod` (`cod`)"
         ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4");

  // 6. Salidas de género (traspasos/mermas)
  q.exec("CREATE TABLE IF NOT EXISTS `salidas_nube` ("
         "  `id_tienda_origen` INT NOT NULL,"
         "  `id_local` INT NOT NULL,"
         "  `cod` VARCHAR(20) NOT NULL,"
         "  `fechaEntrada` DATE NOT NULL,"
         "  `descripcion` CHAR(100) NULL,"
         "  `cantidad` INT NOT NULL DEFAULT 1,"
         "  `fechaCaducidad` DATE NULL,"
         "  `pvp` DOUBLE NULL,"
         "  `idTienda_destino` INT NULL,"
         "  `updated_at` TIMESTAMP DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,"
         "  PRIMARY KEY (`id_tienda_origen`, `id_local`),"
         "  INDEX `idx_origen` (`id_tienda_origen`),"
         "  INDEX `idx_destino` (`idTienda_destino`),"
         "  INDEX `idx_fecha` (`fechaEntrada`)"
         ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4");

  // 7. Entradas/Salidas de caja (caja chica/efectivo)
  q.exec("CREATE TABLE IF NOT EXISTS `entradasalida_nube` ("
         "  `id_tienda` INT NOT NULL,"
         "  `id_local` INT NOT NULL,"
         "  `fecha` DATE NULL,"
         "  `hora` TIME NULL,"
         "  `cantidad` DOUBLE NULL,"
         "  `idTiposRentrada` INT NULL,"
         "  `descripcion` VARCHAR(145) NULL,"
         "  `usuario` VARCHAR(45) NULL DEFAULT 'Sin Usuario',"
         "  `updated_at` TIMESTAMP DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,"
         "  PRIMARY KEY (`id_tienda`, `id_local`),"
         "  INDEX `idx_tienda_fecha` (`id_tienda`, `fecha`)"
         ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4");

  // 8. Stock por tienda y lotes en la nube
  // Comprobar si la tabla existe con el esquema antiguo (sin id_local) y migrarla si es necesario
  QSqlQuery qCheck(dbNube);
  if (qCheck.exec("SELECT COUNT(*) FROM information_schema.columns "
                  "WHERE table_schema = (SELECT DATABASE()) AND table_name = 'stock_tiendas_nube' AND column_name = 'id_local'")
      && qCheck.next() && qCheck.value(0).toInt() == 0) {
    q.exec("DROP TABLE IF EXISTS `stock_tiendas_nube`");
  }

  q.exec("CREATE TABLE IF NOT EXISTS `stock_tiendas_nube` ("
         "  `id_tienda` INT NOT NULL,"
         "  `id_local` INT NOT NULL,"
         "  `cod` VARCHAR(20) NOT NULL,"
         "  `lote` VARCHAR(50) NOT NULL DEFAULT '',"
         "  `fecha` DATE NOT NULL DEFAULT '2000-01-01',"
         "  `cantidad` DOUBLE NOT NULL DEFAULT 0.00,"
         "  `stock` DOUBLE GENERATED ALWAYS AS (`cantidad`) VIRTUAL,"
         "  `updated_at` TIMESTAMP DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,"
         "  PRIMARY KEY (`id_tienda`, `id_local`),"
         "  INDEX `idx_tienda_cod` (`id_tienda`, `cod`),"
         "  INDEX `idx_cod` (`cod`),"
         "  INDEX `idx_fecha` (`fecha`)"
         ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4");

  // Estandarizar cotejamientos (collations) para compatibilidad total entre subconsultas
  q.exec("ALTER TABLE `stock_tiendas_nube` CONVERT TO CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci");
  q.exec("ALTER TABLE `lineaspedido_nube` CONVERT TO CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci");
  q.exec("ALTER TABLE `lineasticket_nube` CONVERT TO CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci");
  q.exec("ALTER TABLE `pedidos_nube` CONVERT TO CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci");
  q.exec("ALTER TABLE `tickets_nube` CONVERT TO CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci");

  // 8b. Histórico de stock y mermas en la nube (necesario para SyncManager y estadísticas de mermas)
  q.exec("CREATE TABLE IF NOT EXISTS `historico_stock_nube` ("
         "  `id_tienda` INT NOT NULL,"
         "  `id_local` INT NOT NULL,"
         "  `ean` VARCHAR(20) NOT NULL,"
         "  `lote` VARCHAR(50) NULL DEFAULT '',"
         "  `fecha_caducidad_ant` DATE NULL,"
         "  `fecha_caducidad_new` DATE NULL,"
         "  `stock_ant` DOUBLE NOT NULL DEFAULT 0,"
         "  `stock_new` DOUBLE NOT NULL DEFAULT 0,"
         "  `motivo` VARCHAR(100) NULL DEFAULT '',"
         "  `notas` TEXT NULL,"
         "  `usuario` VARCHAR(50) NULL DEFAULT '',"
         "  `fecha_hora` DATETIME NOT NULL DEFAULT CURRENT_TIMESTAMP,"
         "  `updated_at` TIMESTAMP DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,"
         "  PRIMARY KEY (`id_tienda`, `id_local`),"
         "  INDEX `idx_tienda_fecha` (`id_tienda`, `fecha_hora`),"
         "  INDEX `idx_ean` (`ean`),"
         "  INDEX `idx_motivo` (`motivo`)"
         ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci");

  // 8b. Facturas y albaranes de proveedores en la nube
  q.exec("CREATE TABLE IF NOT EXISTS `facturas_nube` ("
         "  `id_tienda` INT NOT NULL,"
         "  `id_local` INT NOT NULL,"
         "  `nFactura` VARCHAR(50) NOT NULL,"
         "  `fechaFactura` DATE NOT NULL,"
         "  `idProveedor` INT NOT NULL,"
         "  `totalBase` DOUBLE NOT NULL DEFAULT 0,"
         "  `totalIva` DOUBLE NOT NULL DEFAULT 0,"
         "  `totalRe` DOUBLE NOT NULL DEFAULT 0,"
         "  `total` DOUBLE NOT NULL DEFAULT 0,"
         "  `vencimiento` DATE NOT NULL,"
         "  `pagada` TINYINT(1) NOT NULL DEFAULT 0,"
         "  `notas` MEDIUMTEXT DEFAULT NULL,"
         "  `updated_at` TIMESTAMP NULL DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,"
         "  PRIMARY KEY (`id_tienda`, `id_local`),"
         "  INDEX `idx_prov_fecha` (`idProveedor`, `fechaFactura`),"
         "  INDEX `idx_nfactura` (`nFactura`),"
         "  INDEX `idx_vencimiento` (`vencimiento`, `pagada`)"
         ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci");

  q.exec("CREATE TABLE IF NOT EXISTS `albaranes_nube` ("
         "  `id_tienda` INT NOT NULL,"
         "  `id_local` INT NOT NULL,"
         "  `nFactura` VARCHAR(50) NOT NULL,"
         "  `fechaFactura` DATE NOT NULL,"
         "  `idProveedor` INT NOT NULL,"
         "  `totalBase` DOUBLE NOT NULL DEFAULT 0,"
         "  `totalIva` DOUBLE NOT NULL DEFAULT 0,"
         "  `totalRe` DOUBLE NOT NULL DEFAULT 0,"
         "  `total` DOUBLE NOT NULL DEFAULT 0,"
         "  `facturada` TINYINT(1) NOT NULL DEFAULT 0,"
         "  `idFactura` VARCHAR(50) DEFAULT NULL,"
         "  `notas` MEDIUMTEXT DEFAULT NULL,"
         "  `updated_at` TIMESTAMP NULL DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,"
         "  PRIMARY KEY (`id_tienda`, `id_local`),"
         "  INDEX `idx_prov_fecha` (`idProveedor`, `fechaFactura`),"
         "  INDEX `idx_nfactura` (`nFactura`)"
         ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci");

  // Índices analíticos adicionales para máxima velocidad en la nube
  q.exec("ALTER TABLE `lineaspedido_nube` ADD INDEX IF NOT EXISTS `idx_prov_cod` (`idProveedor`, `cod`)");
  q.exec("ALTER TABLE `lineasticket_nube` ADD INDEX IF NOT EXISTS `idx_cod_fecha` (`cod`, `fecha`)");
  q.exec("ALTER TABLE `lineasticket_nube` ADD INDEX IF NOT EXISTS `idx_fecha_tienda` (`fecha`, `id_tienda`)");

  // 9. Vistas analíticas y de integración
  q.exec("CREATE OR REPLACE VIEW vista_ventas_detalladas AS "
         "SELECT l.id_tienda, COALESCE(ti.nombre, CONCAT('Tienda ', l.id_tienda)) AS tienda, "
         "l.nticket AS ticket, l.fecha, "
         "COALESCE(t.hora, ts.hora) AS hora, "
         "COALESCE(t.cliente, ts.cliente, 1) AS id_cliente, "
         "CASE WHEN COALESCE(t.cliente, ts.cliente, 1) = 1 OR c.nombre LIKE '%contado%' THEN 'Cliente contado' "
         "ELSE TRIM(CONCAT(COALESCE(c.nombre, ''), ' ', COALESCE(c.apellidos, ''))) END AS cliente, "
         "COALESCE(c.telefono, '') AS telefono_cliente, l.cod AS codigo_articulo, l.descripcion AS producto, "
         "l.cantidad, l.precio AS pvp_unitario, l.descuento AS descuento_linea, l.totallinea AS total, l.iva, "
         "COALESCE(t.fpago, ts.fpago, 1) AS id_forma_pago, "
         "CASE WHEN COALESCE(fp.efectivo, CASE WHEN COALESCE(t.fpago, ts.fpago, 1) = 1 THEN 1 ELSE 0 END) = 1 THEN 'Efectivo' ELSE 'Tarjeta' END AS forma_pago, "
         "COALESCE(fp.efectivo, CASE WHEN COALESCE(t.fpago, ts.fpago, 1) = 1 THEN 1 ELSE 0 END) AS es_efectivo, "
         "COALESCE(b.id, 0) AS id_fabricante, COALESCE(b.nombre, 'Sin Marca') AS fabricante, "
         "COALESCE(f.id, 0) AS id_familia, COALESCE(f.descripcion, 'Sin Familia') AS familia, "
         "COALESCE(t.usuario, ts.usuario, 1) AS usuario_caja, "
         "CASE WHEN l.nticket LIKE 'B%' OR ts.ticket IS NOT NULL THEN 1 ELSE 0 END AS es_serie_b "
         "FROM lineasticket_nube l "
         "LEFT JOIN tickets_nube t ON l.id_tienda = t.id_tienda AND l.nticket = CAST(t.ticket AS CHAR) AND l.nticket NOT LIKE 'B%' "
         "LEFT JOIN ticketss_nube ts ON l.id_tienda = ts.id_tienda AND l.nticket = CONCAT('B', ts.ticket) "
         "LEFT JOIN fpago fp ON COALESCE(t.fpago, ts.fpago, 1) = fp.id "
         "LEFT JOIN articulos a ON l.cod = a.cod "
         "LEFT JOIN fabricantes b ON a.fabricante = b.id "
         "LEFT JOIN familias f ON a.familia = f.id "
         "LEFT JOIN tiendas ti ON l.id_tienda = ti.id "
         "LEFT JOIN clientes c ON COALESCE(t.cliente, ts.cliente, 1) = c.idCliente");

  q.exec("CREATE OR REPLACE VIEW vista_stock_tiendas AS "
         "SELECT s.id_tienda, COALESCE(t.nombre, CONCAT('Tienda ', s.id_tienda)) AS tienda, "
         "s.cod AS codigo, COALESCE(a.descripcion, 'Sin Descripción') AS producto, s.lote, s.fecha AS caducidad, "
         "COALESCE(b.id, 0) AS id_fabricante, COALESCE(b.nombre, 'Sin Marca') AS fabricante, "
         "COALESCE(f.id, 0) AS id_familia, COALESCE(f.descripcion, 'Sin Familia') AS familia, "
         "COALESCE(a.pvp, 0.00) AS pvp, COALESCE(a.precio_compra, 0.000) AS coste_pvd, "
         "s.cantidad AS stock_actual, 0.00 AS stock_minimo, 0.00 AS stock_maximo, "
         "ROUND(s.cantidad * COALESCE(a.precio_compra, 0.000), 2) AS valor_coste, "
         "ROUND(s.cantidad * COALESCE(a.pvp, 0.00), 2) AS valor_pvp, "
         "CASE "
         "  WHEN s.cantidad <= 0 THEN 'Agotado' "
         "  WHEN s.fecha > '2000-01-01' AND s.fecha < CURDATE() THEN 'Caducado' "
         "  WHEN s.fecha > '2000-01-01' AND s.fecha <= DATE_ADD(CURDATE(), INTERVAL 30 DAY) THEN 'Próximo a caducar' "
         "  ELSE 'Normal' "
         "END AS estado_stock, "
         "COALESCE(a.notas, '') AS notas, "
         "s.updated_at AS ultima_actualizacion "
         "FROM stock_tiendas_nube s "
         "LEFT JOIN articulos a ON s.cod = a.cod "
         "LEFT JOIN tiendas t ON s.id_tienda = t.id "
         "LEFT JOIN fabricantes b ON a.fabricante = b.id "
         "LEFT JOIN familias f ON a.familia = f.id");

  q.exec("CREATE OR REPLACE VIEW vista_compras_clientes AS "
         "SELECT c.idCliente AS id_cliente, TRIM(CONCAT(COALESCE(c.nombre, ''), ' ', COALESCE(c.apellidos, ''))) AS cliente, "
         "COALESCE(c.telefono, '') AS telefono, COALESCE(c.mail, '') AS email, l.id_tienda, "
         "COALESCE(ti.nombre, CONCAT('Tienda ', l.id_tienda)) AS tienda, l.fecha, t.hora, l.nticket AS ticket, "
         "l.cod AS codigo_articulo, l.descripcion AS producto, l.cantidad, l.precio AS pvp_unitario, l.totallinea AS total, "
         "COALESCE(b.nombre, 'Sin Marca') AS fabricante, COALESCE(f.descripcion, 'Sin Familia') AS familia "
         "FROM lineasticket_nube l "
         "JOIN tickets_nube t ON l.id_tienda = t.id_tienda AND l.nticket = t.ticket "
         "JOIN clientes c ON t.cliente = c.idCliente "
         "LEFT JOIN articulos a ON l.cod = a.cod "
         "LEFT JOIN fabricantes b ON a.fabricante = b.id "
         "LEFT JOIN familias f ON a.familia = f.id "
         "LEFT JOIN tiendas ti ON l.id_tienda = ti.id "
         "WHERE t.cliente != 1 AND c.nombre NOT LIKE '%contado%'");

  q.exec("CREATE OR REPLACE VIEW vista_arqueos_diarios AS "
         "SELECT a.id_tienda, COALESCE(t.nombre, CONCAT('Tienda ', a.id_tienda)) AS tienda, "
         "a.id_local AS id_arqueo, a.fecha, a.hora, "
         "(COALESCE(a.ventasEfectivo, 0) + COALESCE(a.ventasTarjeta, 0)) AS total_ventas, "
         "COALESCE(a.ventasEfectivo, 0) AS ventas_efectivo, COALESCE(a.ventasTarjeta, 0) AS ventas_tarjeta, "
         "COALESCE(a.entradas, 0) AS entradas_caja, COALESCE(a.efectivoReal, 0) AS efectivo_real, "
         "COALESCE(a.efectivoContado, 0) AS efectivo_contado, COALESCE(a.descuadre, 0) AS descuadre, "
         "COALESCE(a.usuario, '') AS usuario "
         "FROM arqueos_nube a "
         "LEFT JOIN tiendas t ON a.id_tienda = t.id");

  // 10. Tablas del Asistente IA
  crearTablasIA(dbNube);

  return true;
}

/**
 * @brief Crea o asegura la existencia de las 4 tablas unificadas del subsistema IA.
 * Compatible tanto con MariaDB/MySQL como con SQLite.
 */
bool baseDatos::crearTablasIA(QSqlDatabase &db) {
  if (!db.isOpen()) return false;
  QSqlQuery q(db);
  bool esSqlite = db.driverName().contains("SQLITE", Qt::CaseInsensitive);

  if (esSqlite) {
    // 1. ia_config
    q.exec("CREATE TABLE IF NOT EXISTS ia_config ("
           "id INTEGER PRIMARY KEY, "
           "modelo TEXT NOT NULL, "
           "modelo_embedding TEXT DEFAULT 'nomic-embed-text', "
           "num_ctx INTEGER DEFAULT 32768, "
           "url_servidor TEXT DEFAULT '', "
           "id_tienda_origen INTEGER DEFAULT 1, "
           "updated_at TEXT DEFAULT (datetime('now', 'localtime'))"
           ");");

    // Asegurar columna modelo_embedding en SQLite si la tabla venía de una versión anterior
    {
      bool tieneModeloEmbedding = false;
      if (q.exec("PRAGMA table_info(ia_config)")) {
        while (q.next()) {
          if (q.value("name").toString().compare("modelo_embedding", Qt::CaseInsensitive) == 0) {
            tieneModeloEmbedding = true;
            break;
          }
        }
      }
      if (!tieneModeloEmbedding) {
        q.exec("ALTER TABLE ia_config ADD COLUMN modelo_embedding TEXT DEFAULT 'nomic-embed-text';");
      }
    }

    // 2. ia_conocimiento
    q.exec("CREATE TABLE IF NOT EXISTS ia_conocimiento ("
           "id INTEGER PRIMARY KEY AUTOINCREMENT, "
           "categoria TEXT NOT NULL, "
           "detonantes TEXT NOT NULL, "
           "terminos_clave TEXT NOT NULL, "
           "activo INTEGER DEFAULT 1, "
           "id_tienda_origen INTEGER DEFAULT 1, "
           "updated_at TEXT DEFAULT (datetime('now', 'localtime'))"
           ");");

    // 3. ia_embeddings
    q.exec("CREATE TABLE IF NOT EXISTS ia_embeddings ("
           "id INTEGER PRIMARY KEY AUTOINCREMENT, "
           "cod TEXT NOT NULL, "
           "tipo TEXT NOT NULL DEFAULT 'articulo', "
           "dimensiones INTEGER NOT NULL DEFAULT 768, "
           "texto_hash TEXT NOT NULL, "
           "embedding BLOB NOT NULL, "
           "updated_at TEXT DEFAULT (datetime('now', 'localtime')), "
           "UNIQUE (cod, tipo)"
           ");");

    // Asegurar columna dimensiones en SQLite si la tabla venía de una versión anterior
    {
      bool tieneDimensiones = false;
      if (q.exec("PRAGMA table_info(ia_embeddings)")) {
        while (q.next()) {
          if (q.value("name").toString().compare("dimensiones", Qt::CaseInsensitive) == 0) {
            tieneDimensiones = true;
            break;
          }
        }
      }
      if (!tieneDimensiones) {
        q.exec("ALTER TABLE ia_embeddings ADD COLUMN dimensiones INTEGER NOT NULL DEFAULT 768;");
      }
    }

    // 4. ia_logs_peticiones
    q.exec("CREATE TABLE IF NOT EXISTS ia_logs_peticiones ("
           "id INTEGER PRIMARY KEY AUTOINCREMENT, "
           "id_tienda INTEGER DEFAULT 1, "
           "id_local INTEGER DEFAULT NULL, "
           "usuario TEXT NOT NULL, "
           "modelo TEXT NOT NULL, "
           "peticion TEXT NOT NULL, "
           "respuesta TEXT NOT NULL, "
           "herramientas_usadas TEXT DEFAULT '', "
           "tiempo_ms INTEGER DEFAULT 0, "
           "fecha TEXT NOT NULL, "
           "hora TEXT NOT NULL, "
           "es_correcta INTEGER DEFAULT 0, "
           "comentario_feedback TEXT, "
           "sugerencia_mejora TEXT"
           ");");
  } else {
    // MariaDB / MySQL
    // 1. ia_config
    q.exec("CREATE TABLE IF NOT EXISTS `ia_config` ("
           "  `id` INT PRIMARY KEY, "
           "  `modelo` VARCHAR(100) NOT NULL, "
           "  `modelo_embedding` VARCHAR(100) DEFAULT 'nomic-embed-text', "
           "  `num_ctx` INT DEFAULT 32768, "
           "  `url_servidor` VARCHAR(255) DEFAULT '', "
           "  `id_tienda_origen` INT DEFAULT 1, "
           "  `updated_at` DATETIME DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP"
           ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;");

    q.exec("ALTER TABLE `ia_config` ADD COLUMN IF NOT EXISTS `modelo_embedding` VARCHAR(100) DEFAULT 'nomic-embed-text'");
    q.exec("ALTER TABLE `ia_config` ADD COLUMN IF NOT EXISTS `id_tienda_origen` INT DEFAULT 1");
    q.exec("ALTER TABLE `ia_config` ADD COLUMN IF NOT EXISTS `num_ctx` INT DEFAULT 32768");
    q.exec("ALTER TABLE `ia_config` ADD COLUMN IF NOT EXISTS `url_servidor` VARCHAR(255) DEFAULT ''");
    q.exec("ALTER TABLE `ia_config` ADD COLUMN IF NOT EXISTS `updated_at` DATETIME DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP");

    // 2. ia_conocimiento
    q.exec("CREATE TABLE IF NOT EXISTS `ia_conocimiento` ("
           "  `id` INT AUTO_INCREMENT PRIMARY KEY, "
           "  `categoria` VARCHAR(120) NOT NULL, "
           "  `detonantes` TEXT NOT NULL, "
           "  `terminos_clave` TEXT NOT NULL, "
           "  `activo` TINYINT DEFAULT 1, "
           "  `id_tienda_origen` INT DEFAULT 1, "
           "  `updated_at` DATETIME DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP, "
           "  INDEX `idx_activo` (`activo`)"
           ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;");

    q.exec("ALTER TABLE `ia_conocimiento` ADD COLUMN IF NOT EXISTS `id_tienda_origen` INT DEFAULT 1");
    q.exec("ALTER TABLE `ia_conocimiento` ADD COLUMN IF NOT EXISTS `updated_at` DATETIME DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP");

    // 3. ia_embeddings
    q.exec("CREATE TABLE IF NOT EXISTS `ia_embeddings` ("
           "  `id` INT AUTO_INCREMENT PRIMARY KEY, "
           "  `cod` VARCHAR(64) NOT NULL, "
           "  `tipo` VARCHAR(16) NOT NULL DEFAULT 'articulo', "
           "  `dimensiones` INT NOT NULL DEFAULT 768, "
           "  `texto_hash` VARCHAR(64) NOT NULL, "
           "  `embedding` MEDIUMBLOB NOT NULL, "
           "  `updated_at` DATETIME DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP, "
           "  UNIQUE KEY `uk_cod_tipo` (`cod`, `tipo`), "
           "  INDEX `idx_hash` (`texto_hash`)"
           ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;");

    // Migraciones para ia_embeddings en tablas existentes
    q.exec("ALTER TABLE `ia_embeddings` ADD COLUMN IF NOT EXISTS `dimensiones` INT NOT NULL DEFAULT 768");
    q.exec("ALTER TABLE `ia_embeddings` MODIFY COLUMN `texto_hash` VARCHAR(64) NOT NULL");
    q.exec("ALTER TABLE `ia_embeddings` MODIFY COLUMN `cod` VARCHAR(64) NOT NULL");

    // 4. ia_logs_peticiones
    q.exec("CREATE TABLE IF NOT EXISTS `ia_logs_peticiones` ("
           "  `id` BIGINT AUTO_INCREMENT PRIMARY KEY, "
           "  `id_tienda` INT DEFAULT 1, "
           "  `id_local` BIGINT DEFAULT NULL, "
           "  `usuario` VARCHAR(50) NOT NULL, "
           "  `modelo` VARCHAR(100) NOT NULL, "
           "  `peticion` TEXT NOT NULL, "
           "  `respuesta` MEDIUMTEXT NOT NULL, "
           "  `herramientas_usadas` VARCHAR(255) DEFAULT '', "
           "  `tiempo_ms` INT DEFAULT 0, "
           "  `fecha` DATE NOT NULL, "
           "  `hora` TIME NOT NULL, "
           "  `es_correcta` TINYINT DEFAULT 0 COMMENT '0: Sin evaluar, 1: Correcta, -1: Incorrecta', "
           "  `comentario_feedback` TEXT NULL, "
           "  `sugerencia_mejora` TEXT NULL, "
           "  INDEX `idx_fecha` (`fecha`), "
           "  INDEX `idx_correcta` (`es_correcta`), "
           "  INDEX `idx_tienda_fecha` (`id_tienda`, `fecha`)"
           ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;");

    q.exec("ALTER TABLE `ia_logs_peticiones` ADD COLUMN IF NOT EXISTS `id_local` BIGINT DEFAULT NULL");
    // Asegurar que idx_tienda_local sea UNIQUE KEY para que ON DUPLICATE KEY UPDATE funcione al actualizar feedback
    QSqlQuery qIdx(db);
    if (qIdx.exec("SELECT non_unique FROM information_schema.statistics "
                  "WHERE table_schema = DATABASE() AND table_name = 'ia_logs_peticiones' "
                  "AND index_name = 'idx_tienda_local' LIMIT 1")) {
      if (qIdx.next()) {
        if (qIdx.value(0).toInt() != 0) {
          // Eliminar duplicados previos conservando el registro más reciente por (id_tienda, id_local)
          q.exec("DELETE t1 FROM `ia_logs_peticiones` t1 "
                 "INNER JOIN `ia_logs_peticiones` t2 "
                 "WHERE t1.id < t2.id AND t1.id_tienda = t2.id_tienda "
                 "AND t1.id_local IS NOT NULL AND t1.id_local = t2.id_local");
          q.exec("ALTER TABLE `ia_logs_peticiones` DROP INDEX `idx_tienda_local`");
          q.exec("ALTER TABLE `ia_logs_peticiones` ADD UNIQUE INDEX `idx_tienda_local` (`id_tienda`, `id_local`)");
        }
      } else {
        q.exec("ALTER TABLE `ia_logs_peticiones` ADD UNIQUE INDEX `idx_tienda_local` (`id_tienda`, `id_local`)");
      }
    }
  }

  return true;
}

namespace {

/**
 * @brief Abre una conexión a la nube segura para el hilo actual.
 *        En el hilo GUI reutiliza SyncManager::CONEXION_NUBE; en hilos secundarios
 *        crea una conexión QMYSQL independiente (sin QSqlDatabase::cloneDatabase).
 */
bool abrirConexionNubeHilo(const QString &prefijo, QSqlDatabase &dbNubeOut,
                           QString &connNameOut, bool &connPropiaOut) {
  connPropiaOut = false;
  if (QThread::currentThread() == QCoreApplication::instance()->thread()) {
    if (!QSqlDatabase::contains(SyncManager::CONEXION_NUBE)) {
      return false;
    }
    dbNubeOut = QSqlDatabase::database(SyncManager::CONEXION_NUBE);
    connNameOut = SyncManager::CONEXION_NUBE;
    return dbNubeOut.isOpen();
  }

  const SyncManager::ParamsConexionNube params = SyncManager::obtenerParamsNube();
  if (!params.valido || params.host.isEmpty() || params.dbName.isEmpty()) {
    return false;
  }

  connNameOut =
      prefijo + QStringLiteral("_") + QUuid::createUuid().toString(QUuid::WithoutBraces);
  connPropiaOut = true;
  dbNubeOut = QSqlDatabase::addDatabase(QStringLiteral("QMYSQL"), connNameOut);
  dbNubeOut.setHostName(params.host);
  if (params.port > 0) {
    dbNubeOut.setPort(params.port);
  }
  dbNubeOut.setDatabaseName(params.dbName);
  dbNubeOut.setUserName(params.user);
  dbNubeOut.setPassword(params.pass);
  if (!params.connectOptions.isEmpty()) {
    dbNubeOut.setConnectOptions(params.connectOptions);
  }

  if (!dbNubeOut.open()) {
    dbNubeOut = QSqlDatabase();
    QSqlDatabase::removeDatabase(connNameOut);
    connPropiaOut = false;
    return false;
  }

  QSqlQuery qTz(dbNubeOut);
  qTz.exec(QStringLiteral("SET time_zone = '+00:00'"));
  return true;
}

void cerrarConexionNubeHilo(QSqlDatabase &dbNube, const QString &connName,
                            bool connPropia) {
  if (!connPropia) {
    return;
  }
  dbNube.close();
  dbNube = QSqlDatabase();
  QSqlDatabase::removeDatabase(connName);
}

} // namespace

/**
 * @brief Sube un ticket y sus líneas a la base de datos central en la nube.
 */
bool baseDatos::subirTicketNube(int idTienda, int nTicket, const QString &fecha, const QString &hora,
                               double total, int fpago, int cliente, int usuario,
                               const QList<QVariantMap> &lineas,
                               double base, double iva, double descuento,
                               int cobrado, double entrega, double cambio) {
  QString connName;
  bool connPropia = false;
  QSqlDatabase dbNube;
  if (!abrirConexionNubeHilo(QStringLiteral("NubeUpload"), dbNube, connName, connPropia)) {
    return false;
  }

  // Si base e iva vienen a 0 pero tenemos líneas, calcularlos a partir de las líneas
  if (qFuzzyIsNull(base) && qFuzzyIsNull(iva) && !lineas.isEmpty()) {
    double sumaBase = 0.0;
    double sumaIva = 0.0;
    for (const QVariantMap &l : lineas) {
      double totLin = l.value("totallinea").toDouble();
      double tipoIva = l.value("iva").toDouble();
      double bLin = totLin / (1.0 + (tipoIva / 100.0));
      sumaBase += bLin;
      sumaIva += (totLin - bLin);
    }
    base = sumaBase;
    iva = sumaIva;
  }

  bool exito = true;
  {
    QSqlQuery q(dbNube);
    q.prepare("INSERT INTO tickets_nube (id_tienda, ticket, usuario, cliente, fecha, hora, "
              "base, iva, descuento, total, fpago, cobrado, entrega, cambio) "
              "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
              "ON DUPLICATE KEY UPDATE usuario=VALUES(usuario), cliente=VALUES(cliente), "
              "fecha=VALUES(fecha), hora=VALUES(hora), base=VALUES(base), iva=VALUES(iva), "
              "descuento=VALUES(descuento), total=VALUES(total), fpago=VALUES(fpago), "
              "cobrado=VALUES(cobrado), entrega=VALUES(entrega), cambio=VALUES(cambio)");
    q.bindValue(0, idTienda);
    q.bindValue(1, nTicket);
    q.bindValue(2, usuario > 0 ? usuario : 1);
    q.bindValue(3, cliente > 0 ? cliente : 1);
    q.bindValue(4, fecha);
    q.bindValue(5, hora);
    q.bindValue(6, base);
    q.bindValue(7, iva);
    q.bindValue(8, descuento);
    q.bindValue(9, total);
    q.bindValue(10, fpago);
    q.bindValue(11, cobrado);
    q.bindValue(12, entrega);
    q.bindValue(13, cambio);

    if (!q.exec()) {
      qDebug() << "baseDatos::subirTicketNube error cabecera:" << q.lastError().text();
      exito = false;
    } else if (!lineas.isEmpty()) {
      // Insertar o actualizar cada línea en lineasticket_nube incluyendo id_local, fecha y hora (obligatorios en el esquema)
      for (const QVariantMap &l : lineas) {
        int idLocal = l.value("id_local").toInt();
        if (idLocal <= 0) {
          continue; // Si no hay id_local válido, SyncManager lo subirá desde sync_cola con su PK real
        }
        QSqlQuery qL(dbNube);
        qL.prepare("INSERT INTO lineasticket_nube (id_tienda, id_local, nticket, cod, descripcion, "
                   "cantidad, precio, iva, descuento, totallinea, fecha, hora) "
                   "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
                   "ON DUPLICATE KEY UPDATE nticket=VALUES(nticket), cod=VALUES(cod), "
                   "descripcion=VALUES(descripcion), cantidad=VALUES(cantidad), precio=VALUES(precio), "
                   "iva=VALUES(iva), descuento=VALUES(descuento), totallinea=VALUES(totallinea), "
                   "fecha=VALUES(fecha), hora=VALUES(hora)");
        qL.bindValue(0, idTienda);
        qL.bindValue(1, idLocal);
        qL.bindValue(2, QString::number(nTicket));
        qL.bindValue(3, l.value("cod").toString());
        qL.bindValue(4, l.value("descripcion").toString());
        qL.bindValue(5, l.value("cantidad").toDouble());
        qL.bindValue(6, l.value("precio").toDouble());
        qL.bindValue(7, l.value("iva").toDouble());
        qL.bindValue(8, l.value("descuento").toDouble());
        qL.bindValue(9, l.value("totallinea").toDouble());
        qL.bindValue(10, fecha);
        qL.bindValue(11, hora);
        if (!qL.exec()) {
          qDebug() << "baseDatos::subirTicketNube error línea:" << qL.lastError().text();
          exito = false;
        }
      }
    }
  }

  cerrarConexionNubeHilo(dbNube, connName, connPropia);

  return exito;
}

/**
 * @brief Sube un arqueo de caja a la base de datos central en la nube.
 *        Utiliza una conexión independiente si se ejecuta desde un hilo secundario.
 */
bool baseDatos::subirArqueoNube(int idTienda, int idLocal, const QString &fecha, const QString &hora,
                               const QString &usuario, double efectivoReal, double vEfectivo,
                               double vTarjeta, double descuadre, double contado, double entradasSalidas) {
  QString connName;
  bool connPropia = false;
  QSqlDatabase dbNube;
  if (!abrirConexionNubeHilo(QStringLiteral("NubeArqueoUpload"), dbNube, connName, connPropia)) {
    return false;
  }

  bool exito = true;
  {
    QSqlQuery q(dbNube);
    q.prepare("INSERT INTO arqueos_nube (id_tienda, id_local, fecha, hora, "
              "ventasEfectivo, ventasTarjeta, entradas, efectivoReal, "
              "descuadre, efectivoContado, usuario) "
              "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
              "ON DUPLICATE KEY UPDATE fecha=VALUES(fecha), hora=VALUES(hora), "
              "ventasEfectivo=VALUES(ventasEfectivo), ventasTarjeta=VALUES(ventasTarjeta), "
              "entradas=VALUES(entradas), efectivoReal=VALUES(efectivoReal), "
              "descuadre=VALUES(descuadre), efectivoContado=VALUES(efectivoContado), "
              "usuario=VALUES(usuario)");
    q.bindValue(0, idTienda);
    q.bindValue(1, idLocal);
    q.bindValue(2, fecha);
    q.bindValue(3, hora);
    q.bindValue(4, vEfectivo);
    q.bindValue(5, vTarjeta);
    q.bindValue(6, entradasSalidas);
    q.bindValue(7, efectivoReal);
    q.bindValue(8, descuadre);
    q.bindValue(9, contado);
    q.bindValue(10, usuario);

    if (!q.exec()) {
      qDebug() << "baseDatos::subirArqueoNube error:" << q.lastError().text();
      exito = false;
    }
  }

  cerrarConexionNubeHilo(dbNube, connName, connPropia);

  return exito;
}

/**
 * @brief Sube un pedido a proveedor y sus líneas a la nube respetando el esquema real de pedidos_nube y lineaspedido_nube.
 */
bool baseDatos::subirPedidoNube(int idTienda, int idLocal, const QString &nDoc, int idProv,
                               const QString &fechaPed, const QString &fechaEnt, double total,
                               const QString &estado, const QString &notas,
                               const QList<QVariantMap> &lineas) {
  Q_UNUSED(fechaEnt);
  if (!QSqlDatabase::contains(SyncManager::CONEXION_NUBE) ||
      !QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen()) {
    return false;
  }

  QSqlDatabase dbNube = QSqlDatabase::database(SyncManager::CONEXION_NUBE);
  QSqlQuery q(dbNube);
  int nLineas = lineas.size();
  int nArticulos = 0;
  double totalBase = 0.0;
  double totalIva = 0.0;
  double totalRe = 0.0;
  for (const QVariantMap &l : lineas) {
    nArticulos += l.value("cantidad").toInt();
    totalBase += l.value("totalbase", l.value("totallinea")).toDouble();
    totalIva += l.value("iva").toDouble();
    totalRe += l.value("re").toDouble();
  }

  q.prepare("INSERT INTO pedidos_nube (id_tienda, id_local, idProveedor, npedido, fechaPedido, "
            "nLineas, nArticulos, totalbase, totaliva, totalre, total, nFactura, notas) "
            "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
            "ON DUPLICATE KEY UPDATE idProveedor=VALUES(idProveedor), npedido=VALUES(npedido), "
            "fechaPedido=VALUES(fechaPedido), nLineas=VALUES(nLineas), nArticulos=VALUES(nArticulos), "
            "totalbase=VALUES(totalbase), totaliva=VALUES(totaliva), totalre=VALUES(totalre), "
            "total=VALUES(total), nFactura=VALUES(nFactura), notas=VALUES(notas)");
  q.bindValue(0, idTienda);
  q.bindValue(1, idLocal);
  q.bindValue(2, idProv);
  q.bindValue(3, nDoc);
  q.bindValue(4, fechaPed);
  q.bindValue(5, nLineas);
  q.bindValue(6, nArticulos);
  q.bindValue(7, totalBase);
  q.bindValue(8, totalIva);
  q.bindValue(9, totalRe);
  q.bindValue(10, total);
  q.bindValue(11, estado);
  q.bindValue(12, notas);

  if (!q.exec()) {
    qDebug() << "baseDatos::subirPedidoNube error:" << q.lastError().text();
    return false;
  }

  // Actualizar líneas con id_local válido
  for (const QVariantMap &l : lineas) {
    int idLineaLocal = l.value("id_local", l.value("id")).toInt();
    if (idLineaLocal <= 0) {
      continue;
    }
    QSqlQuery qL(dbNube);
    qL.prepare("INSERT INTO lineaspedido_nube (id_tienda, id_local, nDocumento, idProveedor, cod, "
               "descripcion, cantidad, bonificacion, lote, fc, costo, descuento1, base, tipoIva, "
               "totalbase, iva, re, pvp) "
               "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
               "ON DUPLICATE KEY UPDATE nDocumento=VALUES(nDocumento), idProveedor=VALUES(idProveedor), "
               "cod=VALUES(cod), descripcion=VALUES(descripcion), cantidad=VALUES(cantidad), "
               "bonificacion=VALUES(bonificacion), lote=VALUES(lote), fc=VALUES(fc), costo=VALUES(costo), "
               "descuento1=VALUES(descuento1), base=VALUES(base), tipoIva=VALUES(tipoIva), "
               "totalbase=VALUES(totalbase), iva=VALUES(iva), re=VALUES(re), pvp=VALUES(pvp)");
    qL.bindValue(0, idTienda);
    qL.bindValue(1, idLineaLocal);
    qL.bindValue(2, nDoc);
    qL.bindValue(3, idProv);
    qL.bindValue(4, l.value("cod").toString());
    qL.bindValue(5, l.value("descripcion").toString());
    qL.bindValue(6, l.value("cantidad").toInt());
    qL.bindValue(7, l.value("bonificacion").toInt());
    qL.bindValue(8, l.value("lote").toString());
    qL.bindValue(9, l.value("fc").toString().isEmpty() ? QVariant(QMetaType(QMetaType::QString)) : l.value("fc"));
    qL.bindValue(10, l.value("costo", l.value("precio")).toDouble());
    qL.bindValue(11, l.value("descuento1").toDouble());
    qL.bindValue(12, l.value("base").toDouble());
    qL.bindValue(13, l.value("tipoIva").toDouble());
    qL.bindValue(14, l.value("totalbase", l.value("totallinea")).toDouble());
    qL.bindValue(15, l.value("iva").toDouble());
    qL.bindValue(16, l.value("re").toDouble());
    qL.bindValue(17, l.value("pvp").toDouble());
    qL.exec();
  }

  return true;
}

/**
 * @brief Sube un lote de un producto en esta tienda a la tabla stock_tiendas_nube.
 */
bool baseDatos::subirLoteTiendaNube(int idTienda, int idLocal, const QString &cod, const QString &lote, const QString &fecha, double cantidad) {
  if (!QSqlDatabase::contains(SyncManager::CONEXION_NUBE) ||
      !QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen()) {
    return false;
  }

  QSqlDatabase dbNube = QSqlDatabase::database(SyncManager::CONEXION_NUBE);
  QSqlQuery q(dbNube);
  q.prepare("INSERT INTO stock_tiendas_nube (id_tienda, id_local, cod, lote, fecha, cantidad) "
            "VALUES (?, ?, ?, ?, ?, ?) "
            "ON DUPLICATE KEY UPDATE cod=VALUES(cod), lote=VALUES(lote), fecha=VALUES(fecha), cantidad=VALUES(cantidad)");
  q.bindValue(0, idTienda);
  q.bindValue(1, idLocal);
  q.bindValue(2, cod);
  q.bindValue(3, lote);
  q.bindValue(4, fecha.isEmpty() ? "2000-01-01" : fecha);
  q.bindValue(5, cantidad);
  return q.exec();
}

/**
 * @brief Sube la foto de stock de un producto en esta tienda a la nube (método de compatibilidad).
 */
bool baseDatos::subirStockTiendaNube(int idTienda, const QString &cod, double stock, double min, double max) {
  Q_UNUSED(min);
  Q_UNUSED(max);
  return subirLoteTiendaNube(idTienda, 0, cod, "", "2000-01-01", stock);
}

/**
 * @brief Vuelca todo el histórico de tickets, líneas, arqueos y lotes/stock local a la nube.
 */
bool baseDatos::volcarHistoricoLocalANube(int idTienda, const QString &fechaDesde, QString &resumenResultado) {
  if (!inicializarEsquemaNube()) {
    resumenResultado = "No hay conexión abierta con la base de datos en la nube.";
    return false;
  }

  QSqlDatabase dbLocal = QSqlDatabase::database(conf ? conf->getConexionLocal() : "DB");
  if (!dbLocal.isOpen()) {
    resumenResultado = "Base de datos local no disponible.";
    return false;
  }

  int ticketsSubidos = 0;
  int arqueosSubidos = 0;
  int lotesSubidos = 0;

  // 1. Precargar todas las líneas de tickets en bloque incluyendo id (id_local) para evitar N+1 consultas
  QHash<int, QList<QVariantMap>> lineasPorTicket;
  QSqlQuery qLineasAll(dbLocal);
  qLineasAll.prepare("SELECT id, nticket, cod, descripcion, cantidad, precio, iva, descuento, totallinea "
                     "FROM lineasticket WHERE fecha >= ? AND nticket NOT LIKE 'B%'");
  qLineasAll.bindValue(0, fechaDesde);
  if (qLineasAll.exec()) {
    while (qLineasAll.next()) {
      int tktId = qLineasAll.value("nticket").toInt();
      if (tktId <= 0) continue;
      QVariantMap lm;
      lm["id_local"] = qLineasAll.value("id").toInt();
      lm["cod"] = qLineasAll.value("cod").toString();
      lm["descripcion"] = qLineasAll.value("descripcion").toString();
      lm["cantidad"] = qLineasAll.value("cantidad").toDouble();
      lm["precio"] = qLineasAll.value("precio").toDouble();
      lm["iva"] = qLineasAll.value("iva").toDouble();
      lm["descuento"] = qLineasAll.value("descuento").toDouble();
      lm["totallinea"] = qLineasAll.value("totallinea").toDouble();
      lineasPorTicket[tktId].append(lm);
    }
  }

  // Subir Tickets asociando las líneas precargadas
  QSqlQuery qTickets(dbLocal);
  qTickets.prepare("SELECT ticket, usuario, cliente, DATE_FORMAT(fecha, '%Y-%m-%d') as fecha_fmt, "
                   "hora, base, iva, descuento, total, fpago, cobrado, entrega, cambio "
                   "FROM tickets WHERE fecha >= ?");
  qTickets.bindValue(0, fechaDesde);

  if (qTickets.exec()) {
    while (qTickets.next()) {
      int nTkt = qTickets.value("ticket").toInt();
      QString f = qTickets.value("fecha_fmt").toString();
      QString h = qTickets.value("hora").toString();
      double baseImp = qTickets.value("base").toDouble();
      double ivaImp = qTickets.value("iva").toDouble();
      double descImp = qTickets.value("descuento").toDouble();
      double tot = qTickets.value("total").toDouble();
      int fp = qTickets.value("fpago").toInt();
      int cob = qTickets.value("cobrado").toInt();
      double ent = qTickets.value("entrega").toDouble();
      double cam = qTickets.value("cambio").toDouble();
      int cli = qTickets.value("cliente").toInt();
      int usu = qTickets.value("usuario").toInt();

      QList<QVariantMap> lineas = lineasPorTicket.value(nTkt);

      if (subirTicketNube(idTienda, nTkt, f, h, tot, fp, cli, usu, lineas,
                          baseImp, ivaImp, descImp, cob, ent, cam)) {
        ticketsSubidos++;
      }
    }
  }

  // 2. Subir Arqueos usando las columnas reales de la tabla arqueos
  QSqlQuery qArqueos(dbLocal);
  qArqueos.prepare("SELECT id, DATE_FORMAT(fecha, '%Y-%m-%d') as fecha_fmt, hora, usuario, "
                   "efectivoReal, ventasEfectivo, ventasTarjeta, descuadre, efectivoContado, entradas "
                   "FROM arqueos WHERE fecha >= ?");
  qArqueos.bindValue(0, fechaDesde);

  if (qArqueos.exec()) {
    while (qArqueos.next()) {
      int idLocal = qArqueos.value("id").toInt();
      QString f = qArqueos.value("fecha_fmt").toString();
      QString h = qArqueos.value("hora").toString();
      QString usu = qArqueos.value("usuario").toString();
      double efReal = qArqueos.value("efectivoReal").toDouble();
      double vEf = qArqueos.value("ventasEfectivo").toDouble();
      double vTar = qArqueos.value("ventasTarjeta").toDouble();
      double desc = qArqueos.value("descuadre").toDouble();
      double cont = qArqueos.value("efectivoContado").toDouble();
      double es = qArqueos.value("entradas").toDouble();

      if (subirArqueoNube(idTienda, idLocal, f, h, usu, efReal, vEf, vTar, desc, cont, es)) {
        arqueosSubidos++;
      }
    }
  }

  // 3. Subir Lotes y Stock actual por tienda en lotes (batching + transacción) filtrando cantidad <> 0
  QSqlQuery qStock(dbLocal);
  if (qStock.exec("SELECT id, ean, lote, DATE_FORMAT(fecha, '%Y-%m-%d') as fecha_fmt, cantidad "
                  "FROM lotes WHERE cantidad <> 0")) {
    struct LoteRow {
      int idLote;
      QString cod;
      QString lote;
      QString fecha;
      double cant;
    };
    QList<LoteRow> loteBatch;
    loteBatch.reserve(300);

    QSqlDatabase dbNube = QSqlDatabase::database(SyncManager::CONEXION_NUBE);
    auto flushLotes = [&]() {
      if (loteBatch.isEmpty() || !dbNube.isOpen())
        return;
      QStringList placeholders;
      placeholders.reserve(loteBatch.size());
      for (int i = 0; i < loteBatch.size(); ++i) {
        placeholders << QStringLiteral("(?, ?, ?, ?, ?, ?)");
      }
      QSqlQuery qBatch(dbNube);
      qBatch.prepare(
          QStringLiteral("INSERT INTO stock_tiendas_nube "
                         "(id_tienda, id_lote_local, cod, lote, fecha, cantidad) VALUES ") +
          placeholders.join(QLatin1String(", ")) +
          QStringLiteral(" ON DUPLICATE KEY UPDATE cod=VALUES(cod), lote=VALUES(lote), "
                         "fecha=VALUES(fecha), cantidad=VALUES(cantidad)"));
      int pIdx = 0;
      for (const LoteRow &r : loteBatch) {
        qBatch.bindValue(pIdx++, idTienda);
        qBatch.bindValue(pIdx++, r.idLote);
        qBatch.bindValue(pIdx++, r.cod);
        qBatch.bindValue(pIdx++, r.lote);
        qBatch.bindValue(pIdx++, r.fecha.isEmpty() ? QStringLiteral("2000-01-01") : r.fecha);
        qBatch.bindValue(pIdx++, r.cant);
      }
      if (qBatch.exec()) {
        lotesSubidos += loteBatch.size();
      }
      loteBatch.clear();
    };

    const bool txStock = dbNube.isOpen() && dbNube.transaction();
    while (qStock.next()) {
      loteBatch.append({qStock.value("id").toInt(),
                        qStock.value("ean").toString(),
                        qStock.value("lote").toString(),
                        qStock.value("fecha_fmt").toString(),
                        qStock.value("cantidad").toDouble()});
      if (loteBatch.size() >= 300) {
        flushLotes();
      }
    }
    flushLotes();
    if (txStock) {
      dbNube.commit();
    }
  }

  resumenResultado = QString("Sincronización completada con éxito:\n"
                             " • %1 tickets con sus líneas subidos a la nube.\n"
                             " • %2 arqueos de caja subidos a la nube.\n"
                             " • %3 lotes de artículos actualizados en la nube.")
                         .arg(ticketsSubidos)
                         .arg(arqueosSubidos)
                         .arg(lotesSubidos);
  return true;
}


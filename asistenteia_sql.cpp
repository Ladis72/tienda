// Seguridad léxica/semántica y ejecución controlada de consultas SQL de AsistenteIA
#include "asistenteia_internal.h"

/**
 * @brief Estructura interna para representar segmentos de una consulta SQL,
 *        diferenciando código ejecutable de literales de texto o
 * identificadores.
 */
struct SqlSegmento {
  QString texto;
  bool esLiteral; // true solo si es literal de texto ('cadena', "cadena");
                  // los identificadores (`tabla`) se analizan como código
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
        // Cierre de backtick: se marca esLiteral=false porque es un
        // identificador SQL (tabla/columna) y debe pasar el validador
        segmentos.append({bufferActual, false});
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

  // 3. Prohibir acceso a tablas de configuración, credenciales y catálogos
  // del sistema
  static const QSet<QString> tablasProhibidas = {
      "CONFIG_NUBE",        "CONFIGLOCAL", "TIENDAS",
      "INFORMATION_SCHEMA", "MYSQL",       "PERFORMANCE_SCHEMA",
      "SYS"};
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
      if (db.isOpen()) {
        if (activa) {
          QSqlQuery qRollback(db);
          qRollback.exec("ROLLBACK");
        }
        // Restaurar max_statement_time a 0 para no afectar al resto del ERP
        QSqlQuery qResetTimeout(db);
        qResetTimeout.exec("SET max_statement_time = 0");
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


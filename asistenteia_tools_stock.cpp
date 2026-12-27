// Herramientas de AsistenteIA: Stock, artículos, síntomas, previsión y caducidades
#include "asistenteia_internal.h"
#include "gestoretiquetascatalogo.h"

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

    QString whereClauseCatalogo = "WHERE 1=1 ";
    for (int i = 0; i < palabras.size(); ++i) {
      int tokenIdx = i + 1;
      whereClauseCatalogo +=
          QString("AND (a.descripcion LIKE :tok%1 OR a.cod = :tok_exact%1 OR "
                  "b.nombre LIKE :tok%1 OR f.descripcion LIKE :tok%1 OR "
                  "a.notas LIKE :tok%1) ")
              .arg(tokenIdx);
    }

    if (!familiaFiltro.isEmpty()) {
      whereClauseCatalogo += "AND f.descripcion LIKE :fam ";
    }
    if (!fabricanteFiltro.isEmpty()) {
      whereClauseCatalogo +=
          "AND (b.nombre LIKE :fab OR a.descripcion LIKE :fab) ";
    }
    if (!proveedorFiltro.isEmpty()) {
      whereClauseCatalogo +=
          "AND a.cod IN (SELECT lp.cod FROM lineaspedido_nube "
          "lp JOIN proveedores prov ON lp.idProveedor = "
          "prov.idProveedor WHERE prov.nombre LIKE :prov) ";
    }

    // Conteo total real de artículos coincidentes en el catálogo
    QString sqlCountNube = "SELECT COUNT(DISTINCT a.cod) "
                           "FROM articulos a "
                           "LEFT JOIN fabricantes b ON a.fabricante = b.id "
                           "LEFT JOIN familias f ON a.familia = f.id " +
                           whereClauseCatalogo;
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

    // Helper para construir la consulta agregada por artículo en nube:
    // suma stock_tiendas_nube por tienda antes de agrupar por artículo para
    // devolver stock_total real y desglose por tienda sin que LIMIT corte tiendas.
    auto construirSqlStockNube = [&](const QString &whereCat) -> QString {
      const QString filtroTiendaSub =
          (idTiendaFiltro > 0)
              ? QString("WHERE s.id_tienda = %1 ").arg(idTiendaFiltro)
              : QString();
      QString sSql =
          "SELECT a.cod, a.descripcion, a.pvp, a.precio_compra, "
          "COALESCE(SUM(st.stock_tienda), 0) AS stock_total, "
          "COALESCE(GROUP_CONCAT("
          "  CONCAT(st.nombre_tienda, ': ', "
          "    IF(st.stock_tienda = FLOOR(st.stock_tienda), "
          "       CAST(CAST(st.stock_tienda AS SIGNED) AS CHAR), "
          "       CAST(ROUND(st.stock_tienda, 2) AS CHAR))) "
          "  ORDER BY st.id_tienda SEPARATOR ', '), 'Sin stock') AS stock_por_tienda, "
          "0 AS stock_min, 0 AS stock_max, a.notas, "
          "COALESCE(b.nombre, '') AS fabricante, "
          "COALESCE(f.descripcion, '') AS familia "
          "FROM articulos a "
          "LEFT JOIN fabricantes b ON a.fabricante = b.id "
          "LEFT JOIN familias f ON a.familia = f.id "
          "LEFT JOIN ("
          "  SELECT s.cod, s.id_tienda, "
          "         COALESCE(t.nombre, CONCAT('Tienda ', s.id_tienda)) AS nombre_tienda, "
          "         SUM(s.cantidad) AS stock_tienda "
          "  FROM stock_tiendas_nube s "
          "  LEFT JOIN tiendas t ON s.id_tienda = t.id " +
          filtroTiendaSub +
          "  GROUP BY s.cod, s.id_tienda, t.nombre"
          ") st ON st.cod = a.cod " +
          whereCat +
          "GROUP BY a.cod, a.descripcion, a.pvp, a.precio_compra, a.notas, "
          "b.nombre, f.descripcion ";

      if (orden.contains("precio_desc") || orden.contains("caro")) {
        sSql += "ORDER BY a.pvp DESC, stock_total DESC ";
      } else if (orden.contains("precio_asc") || orden.contains("barato")) {
        sSql += "ORDER BY a.pvp ASC, stock_total DESC ";
      } else if (orden.contains("stock_asc")) {
        sSql += "ORDER BY stock_total ASC, a.descripcion ASC ";
      } else {
        sSql += "ORDER BY stock_total DESC, a.descripcion ASC ";
      }
      sSql += QString("LIMIT %1").arg(limite);
      return sSql;
    };

    const QString sql = construirSqlStockNube(whereClauseCatalogo);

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
        art["tienda"] =
            (idTiendaFiltro > 0) ? tiendaFiltro : QString("Todas las tiendas");
        art["codigo"] = q.value("cod").toString();
        art["nombre"] = q.value("descripcion").toString();
        art["pvp"] = QString::number(q.value("pvp").toDouble(), 'f', 2) + " €";

        if (conf && conf->permisos() &&
            conf->permisos()->tiene("articulos.coste")) {
          art["coste_pvd"] =
              QString::number(q.value("precio_compra").toDouble(), 'f', 2) +
              " €";
        }

        const double stockTotal = q.value("stock_total").toDouble();
        art["stock_total"] = stockTotal;
        art["stock_actual"] = stockTotal;
        art["stock_por_tienda"] = q.value("stock_por_tienda").toString();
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

          const double stockLocal = q.value("stock_real").toDouble();
          art["stock_total"] = stockLocal;
          art["stock_actual"] = stockLocal;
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
      const QString filtroTiendaNotasSub =
          (idTiendaFiltro > 0)
              ? QString("WHERE s.id_tienda = %1 ").arg(idTiendaFiltro)
              : QString();
      QString whereNotasNube = "WHERE 1=1 ";
      for (int i = 0; i < palabras.size(); ++i) {
        whereNotasNube += QString("AND a.notas LIKE :tok_n%1 ").arg(i + 1);
      }
      if (!familiaFiltro.isEmpty())
        whereNotasNube += "AND f.descripcion LIKE :fam ";
      if (!fabricanteFiltro.isEmpty())
        whereNotasNube +=
            "AND (b.nombre LIKE :fab OR a.descripcion LIKE :fab) ";

      // Agregamos por artículo igual que en la consulta principal de nube
      QString sqlNotasNube =
          "SELECT a.cod, a.descripcion, a.pvp, a.precio_compra, "
          "COALESCE(SUM(st.stock_tienda), 0) AS stock_total, "
          "COALESCE(GROUP_CONCAT("
          "  CONCAT(st.nombre_tienda, ': ', "
          "    IF(st.stock_tienda = FLOOR(st.stock_tienda), "
          "       CAST(CAST(st.stock_tienda AS SIGNED) AS CHAR), "
          "       CAST(ROUND(st.stock_tienda, 2) AS CHAR))) "
          "  ORDER BY st.id_tienda SEPARATOR ', '), 'Sin stock') AS stock_por_tienda, "
          "0 AS stock_min, 0 AS stock_max, a.notas, "
          "COALESCE(f.descripcion, '') AS familia, "
          "COALESCE(b.nombre, '') AS fabricante "
          "FROM articulos a "
          "LEFT JOIN fabricantes b ON a.fabricante = b.id "
          "LEFT JOIN familias f ON a.familia = f.id "
          "LEFT JOIN ("
          "  SELECT s.cod, s.id_tienda, "
          "         COALESCE(t.nombre, CONCAT('Tienda ', s.id_tienda)) AS nombre_tienda, "
          "         SUM(s.cantidad) AS stock_tienda "
          "  FROM stock_tiendas_nube s "
          "  LEFT JOIN tiendas t ON s.id_tienda = t.id " +
          filtroTiendaNotasSub +
          "  GROUP BY s.cod, s.id_tienda, t.nombre"
          ") st ON st.cod = a.cod " +
          whereNotasNube +
          "GROUP BY a.cod, a.descripcion, a.pvp, a.precio_compra, a.notas, "
          "f.descripcion, b.nombre ";
      if (orden.contains("precio_desc"))
        sqlNotasNube += "ORDER BY a.pvp DESC, stock_total DESC ";
      else if (orden.contains("precio_asc"))
        sqlNotasNube += "ORDER BY a.pvp ASC, stock_total DESC ";
      else
        sqlNotasNube += "ORDER BY stock_total DESC, a.descripcion ASC ";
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
          art["tienda"] = (idTiendaFiltro > 0) ? tiendaFiltro
                                               : QString("Todas las tiendas");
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
          const double stockTotal = qNN.value("stock_total").toDouble();
          art["stock_total"] = stockTotal;
          art["stock_actual"] = stockTotal;
          art["stock_por_tienda"] = qNN.value("stock_por_tienda").toString();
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
            const double stockLocal = qNL.value("stock_real").toDouble();
            art["stock_total"] = stockLocal;
            art["stock_actual"] = stockLocal;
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
          const double stockLocal = q.value("stock_real").toDouble();
          art["stock_total"] = stockLocal;
          art["stock_actual"] = stockLocal;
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

  // 3. Calcular el vector embedding de 'indicacion' UNA sola vez y reutilizarlo
  //    para activar Áreas de Fitoterapia y buscar Artículos Semánticos (evita doble HTTP).
  IndexadorEmbeddings *idxEmb = IndexadorEmbeddings::instancia();
  if (idxEmb->totalEnCache() == 0) {
    idxEmb->cargarCache();
  }
  QVector<float> vecIndicacion;
  if (idxEmb->totalEnCache() > 0 && !indicacion.trimmed().isEmpty()) {
    vecIndicacion = idxEmb->obtenerEmbedding(indicacion, true, 3000);
  }

  QList<ResultadoSimilitud> areasSemanticas =
      idxEmb->buscarAreasSimilaresVector(
          vecIndicacion, IndexadorEmbeddings::obtenerUmbralAreas());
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

  // 4. Búsqueda semántica de Artículos mediante Embeddings (reutilizando vecIndicacion)
  QList<ResultadoSimilitud> articulosSemanticos =
      idxEmb->buscarArticulosSimilaresVector(
          vecIndicacion, IndexadorEmbeddings::obtenerTopKArticulos(),
          IndexadorEmbeddings::obtenerUmbralArticulos());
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
        // stock_tiendas_nube tiene una fila por lote, por eso sumamos y
        // agrupamos por tienda
        QJsonArray desgloseTiendasArray;
        QSqlQuery qStk(dbNube);
        qStk.prepare("SELECT t.id as id_tienda, t.nombre as tienda, "
                     "COALESCE(SUM(s.cantidad), 0) as stock_tienda, "
                     "COALESCE((SELECT SUM(l.cantidad) FROM lineasticket_nube "
                     "l WHERE l.id_tienda = t.id AND l.cod = :cod1 AND l.fecha "
                     ">= :f1), 0) as ventas_tienda "
                     "FROM tiendas t "
                     "LEFT JOIN stock_tiendas_nube s ON s.id_tienda = t.id AND "
                     "s.cod = :cod2 "
                     "GROUP BY t.id, t.nombre "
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
 * @brief Consulta etiquetas transversales de catálogo (WooCommerce e internas),
 *        resolviendo sinónimos/alias y listando artículos asociados.
 */
QJsonObject
AsistenteIA::toolConsultarEtiquetasCatalogo(const QJsonObject &args) {
  QJsonObject res;
  QSqlDatabase db = obtenerBaseDatos();
  if (!db.isValid() || !db.isOpen()) {
    res["error"] = QStringLiteral("Base de datos no disponible.");
    return res;
  }

  const QString etiquetaArg = args.value("etiqueta").toString().trimmed();
  const QString grupoArg = args.value("grupo").toString().trimmed();
  const bool soloWeb = args.value("solo_web").toBool(false);
  const int limite = qBound(1, args.value("limite").toInt(50), 100);

  // Modo listado general de etiquetas cuando no se especifica una concreta
  if (etiquetaArg.isEmpty()) {
    const QList<EtiquetaCatalogo> lista =
        GestorEtiquetasCatalogo::listarEtiquetas(
            db, QString(), grupoArg, soloWeb ? 1 : -1);
    QJsonArray arr;
    for (const EtiquetaCatalogo &et : lista) {
      QJsonObject obj;
      obj["nombre"] = et.nombre;
      obj["slug"] = et.slug;
      obj["grupo"] = et.grupo;
      obj["visible_web"] = et.visibleWeb;
      obj["wc_tag_id"] = et.wcTagId;
      obj["num_articulos"] = et.numArticulos;
      obj["num_alias"] = et.numAlias;
      arr.append(obj);
    }
    res["total_etiquetas"] = lista.size();
    res["etiquetas"] = arr;
    return res;
  }

  // Modo consulta de una etiqueta concreta (con resolución de sinónimos/alias)
  const CoincidenciaEtiqueta coinc =
      GestorEtiquetasCatalogo::buscarCoincidencia(db, etiquetaArg, QString(),
                                                  0.78);
  if (coinc.tipo == TipoCoincidenciaEtiqueta::Ninguna) {
    res["encontrada"] = false;
    res["mensaje"] =
        QStringLiteral("No existe ninguna etiqueta ni sinónimo equivalente a '%1'.")
            .arg(etiquetaArg);
    return res;
  }

  const EtiquetaCatalogo &et = coinc.etiqueta;
  res["encontrada"] = true;
  res["etiqueta"] = et.nombre;
  res["grupo"] = et.grupo;
  res["slug"] = et.slug;
  res["visible_web"] = et.visibleWeb;
  res["wc_tag_id"] = et.wcTagId;
  if (coinc.tipo == TipoCoincidenciaEtiqueta::Alias) {
    res["resuelta_por_alias"] = coinc.aliasCoincidente;
  } else if (coinc.tipo == TipoCoincidenciaEtiqueta::SimilarLexica) {
    res["similitud_pct"] = qRound(coinc.similitud * 100.0);
  }

  QJsonArray articulosArr;
  int totalArts = 0;
  QSqlQuery q(db);
  q.prepare(
      "SELECT a.cod, a.descripcion, a.pvp, COALESCE(a.stock, 0) "
      "FROM articulo_etiquetas ae "
      "INNER JOIN articulos a ON a.cod = ae.cod "
      "WHERE ae.etiqueta_uuid = ? AND ae.activo = 1 "
      "ORDER BY a.descripcion ASC");
  q.addBindValue(et.uuid);
  if (q.exec()) {
    while (q.next()) {
      ++totalArts;
      if (articulosArr.size() < limite) {
        QJsonObject item;
        item["codigo"] = q.value(0).toString();
        item["descripcion"] = q.value(1).toString();
        item["pvp"] = QString::number(q.value(2).toDouble(), 'f', 2) + " €";
        item["stock_local"] = q.value(3).toDouble();
        articulosArr.append(item);
      }
    }
  }

  res["total_articulos"] = totalArts;
  res["mostrados"] = articulosArr.size();
  res["articulos"] = articulosArr;
  return res;
}


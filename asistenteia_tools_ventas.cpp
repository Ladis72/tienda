// Herramientas de AsistenteIA: Ventas, arqueos, caja, usuarios y salidas
#include "asistenteia_internal.h"

/**
 * @brief Resumen de ventas entre dos fechas con soporte de tiendas remotas.
 */
QJsonObject AsistenteIA::toolResumenVentas(const QJsonObject &args) {
  QJsonObject res;

  // Validación de permisos (alineada con tienePermisoParaTool)
  if (conf && conf->permisos() && !conf->permisos()->tiene("estadisticas") &&
      !conf->permisos()->tiene("listado_ventas")) {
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
          "WHERE l.fecha >= :f1 AND l.fecha <= :f2 AND l.nticket NOT LIKE "
          "'B%' ";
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
      QString sqlT = "SELECT t.id_tienda, "
                     "COALESCE(ti.nombre, CONCAT('Tienda ', t.id_tienda)) AS "
                     "nombre_tienda, "
                     "COUNT(*) AS num_tickets, "
                     "COALESCE(SUM(t.total), 0) AS total_ventas, "
                     "COALESCE(SUM(CASE WHEN COALESCE(fp.efectivo, CASE WHEN "
                     "t.fpago = 1 THEN 1 ELSE 0 END) = 1 "
                     "THEN t.total ELSE 0 END), 0) AS total_efectivo, "
                     "COALESCE(SUM(CASE WHEN COALESCE(fp.efectivo, CASE WHEN "
                     "t.fpago = 1 THEN 1 ELSE 0 END) = 0 "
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
          "COALESCE(SUM(CASE WHEN v.forma_pago = 'Efectivo' THEN v.total ELSE "
          "0 END), "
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
        QString sqlUD = "SELECT DATE_FORMAT(l.fecha, '%Y-%m-%d') AS f_str, "
                        "COALESCE(SUM(l.cantidad), 0) AS total_unidades "
                        "FROM lineasticket_nube l "
                        "WHERE l.fecha >= :f1 AND l.fecha <= :f2 AND l.nticket "
                        "NOT LIKE 'B%' ";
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
            "COALESCE(SUM(CASE WHEN COALESCE(fp.efectivo, CASE WHEN t.fpago = "
            "1 THEN 1 ELSE 0 END) = 1 "
            "THEN t.total ELSE 0 END), 0) AS total_efectivo, "
            "COALESCE(SUM(CASE WHEN COALESCE(fp.efectivo, CASE WHEN t.fpago = "
            "1 THEN 1 ELSE 0 END) = 0 "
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
            "COUNT(DISTINCT CONCAT(v.id_tienda, '-', v.ticket)) as "
            "num_tickets, "
            "COALESCE(SUM(v.cantidad), 0) as total_unidades, "
            "COALESCE(SUM(v.total), 0) as total_ventas, "
            "COALESCE(SUM(CASE WHEN v.forma_pago = 'Efectivo' THEN v.total "
            "ELSE 0 "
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
 * @brief Obtiene el ranking de artículos más vendidos con filtros por fecha,
 * fabricante, familia o tienda.
 */
QJsonObject AsistenteIA::toolProductosMasVendidos(const QJsonObject &args) {
  QJsonObject res;

  // Validación de permisos (alineada con tienePermisoParaTool)
  if (conf && conf->permisos() && !conf->permisos()->tiene("estadisticas") &&
      !conf->permisos()->tiene("listado_ventas")) {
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

  // Validación de permisos (alineada con tienePermisoParaTool)
  if (conf && conf->permisos() && !conf->permisos()->tiene("estadisticas")) {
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
    static const QRegularExpression regH(
        "^(\\d{1,2})(?::(\\d{1,2}))?(?::(\\d{1,2}))?$");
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
      int mm =
          mH.captured(2).isEmpty() ? 0 : qBound(0, mH.captured(2).toInt(), 59);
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

  bool incluirProductos =
      args.value("incluir_productos").toBool(false) ||
      agruparPor.contains("prod") || agruparPor.contains("art") ||
      (!horaI.isEmpty() &&
       (userText.contains("producto") || userText.contains("articul") ||
        userText.contains("artícul") ||
        userText.contains("que se ha vendido") ||
        userText.contains("qué se ha vendido")));

  bool esMensual = !incluirProductos && (agruparPor.contains("mes") ||
                                         agruparPor.contains("mensual"));
  bool esDiasSemana =
      !incluirProductos && !esMensual &&
      (agruparPor.contains("dia") || agruparPor.contains("semana"));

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
      sqlP +=
          "GROUP BY l.cod, l.descripcion "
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
      sqlP +=
          "GROUP BY l.cod, l.descripcion "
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
    res["total_facturado_mostrado"] =
        QString::number(totalImporte, 'f', 2) + " €";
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

  if ((!horaI.isEmpty() || !horaF.isEmpty()) &&
      args.value("limite").toInt() <= 0 && args.value("limit").toInt() <= 0) {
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


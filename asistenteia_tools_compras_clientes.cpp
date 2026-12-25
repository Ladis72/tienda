// Herramientas de AsistenteIA: Compras, proveedores, pedidos, traspasos, clientes, vales y encargos
#include "asistenteia_internal.h"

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

  QString norm = nombreCli.toLower();
  bool esListadoPeriodo =
      norm.contains("todos") ||
      (idCliente <= 0 && nombreCli.isEmpty() &&
       !args.value("top_clientes").toBool() && !args.value("ranking").toBool());

  int limite = args.value("limite").toInt();
  if (limite <= 0)
    limite = args.value("limit").toInt();
  if (esPeticionDeUnSoloRegistro(obtenerUltimoTextoUsuario(), args)) {
    limite = 1;
  } else if (limite <= 0) {
    limite = esListadoPeriodo ? 50 : 10;
  } else if (limite > 100) {
    limite = 100;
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

  // 0. Comprobar si se solicita un RANKING / TOP o un listado completo de
  // clientes que han comprado en un periodo
  bool esRanking = esListadoPeriodo || args.value("top_clientes").toBool() ||
                   args.value("ranking").toBool() || norm.contains("top") ||
                   norm.contains("ranking") || norm.contains("mayor") ||
                   norm.contains("gasto") || norm.contains("volumen");

  if (esRanking) {
    QString tiendaFiltro = args.value("tienda").toString().trimmed();
    if (tiendaFiltro.isEmpty())
      tiendaFiltro = args.value("store").toString().trimmed();
    int idTiendaFiltro =
        tiendaFiltro.isEmpty() ? 0 : resolverIdTiendaFiltro(tiendaFiltro);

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

    // Detectar si el usuario pide los clientes desglosados por cada tienda
    const QString ultimoTxtUser = obtenerUltimoTextoUsuario().toLower();
    bool desglosarPorTienda =
        args.value("desglosar_por_tienda").toBool(false) ||
        args.value("por_tienda").toBool(false) ||
        tiendaFiltro.toLower().contains("separad") ||
        (idTiendaFiltro == 0 && (ultimoTxtUser.contains("por separado") ||
                                 ultimoTxtUser.contains("cada tienda") ||
                                 ultimoTxtUser.contains("por tienda")));

    // Desglose por tienda en una sola consulta SQL cuando estamos en modo nube
    if (esNube && desglosarPorTienda && idTiendaFiltro == 0) {
      const int limPorTienda = qMin(limite, 15);
      QString orderByTienda =
          esListadoPeriodo
              ? "ORDER BY t.id_tienda ASC, MAX(t.fecha) DESC, volumen_compras DESC "
              : "ORDER BY t.id_tienda ASC, volumen_compras DESC ";

      QSqlQuery qT(db);
      QString sqlT =
          "SELECT t.id_tienda, "
          "COALESCE(ti.nombre, CONCAT('Tienda ', t.id_tienda)) as nombre_tienda, "
          "c.idCliente as id_cliente, "
          "CONCAT(c.nombre, ' ', COALESCE(c.apellidos, '')) as cliente, "
          "COALESCE(c.telefono, '') as telefono, "
          "SUM(t.total) as volumen_compras, "
          "COUNT(DISTINCT CONCAT(t.id_tienda, '-', t.ticket)) as total_tickets, "
          "DATE_FORMAT(MAX(t.fecha), '%Y-%m-%d') as ultima_compra "
          "FROM tickets_nube t "
          "JOIN clientes c ON t.cliente = c.idCliente "
          "LEFT JOIN tiendas ti ON t.id_tienda = ti.id "
          "WHERE t.fecha >= :f1 AND t.fecha <= :f2 AND t.cliente > 1 "
          "GROUP BY t.id_tienda, ti.nombre, c.idCliente, c.nombre, c.apellidos, c.telefono " +
          orderByTienda;
      qT.prepare(sqlT);
      qT.bindValue(":f1", fechaI);
      qT.bindValue(":f2", fechaF);

      struct InfoTiendaClientes {
        int idTienda = 0;
        QString nombre;
        int totalClientes = 0;
        QJsonArray clientes;
      };
      QList<InfoTiendaClientes> listaTiendas;
      QMap<int, int> indicePorTienda;

      if (qT.exec()) {
        while (qT.next()) {
          const int idT = qT.value("id_tienda").toInt();
          if (!indicePorTienda.contains(idT)) {
            InfoTiendaClientes info;
            info.idTienda = idT;
            info.nombre = qT.value("nombre_tienda").toString().trimmed();
            indicePorTienda.insert(idT, listaTiendas.size());
            listaTiendas.append(info);
          }
          InfoTiendaClientes &info = listaTiendas[indicePorTienda.value(idT)];
          info.totalClientes++;

          // Limitar clientes mostrados por tienda para no saturar el contexto
          if (info.clientes.size() < limPorTienda) {
            QJsonObject item;
            item["posicion"] = info.clientes.size() + 1;
            item["id_cliente"] = qT.value("id_cliente").toInt();
            item["cliente"] = qT.value("cliente").toString().trimmed();
            item["volumen_compras"] =
                QString::number(qT.value("volumen_compras").toDouble(), 'f', 2) +
                " €";
            item["total_tickets"] = qT.value("total_tickets").toInt();
            item["ultima_compra"] = qT.value("ultima_compra").toString();
            const QString tel = qT.value("telefono").toString().trimmed();
            item["telefono"] = !tel.isEmpty() ? tel : "No registrado";
            info.clientes.append(item);
          }
        }
      }

      QJsonArray desgloseTiendas;
      for (const InfoTiendaClientes &info : listaTiendas) {
        QJsonObject objTienda;
        objTienda["id_tienda"] = info.idTienda;
        objTienda["tienda"] = info.nombre;
        objTienda["total_clientes_tienda"] = info.totalClientes;
        objTienda["clientes_mostrados"] = info.clientes.size();
        objTienda["clientes"] = info.clientes;
        desgloseTiendas.append(objTienda);
      }

      res["tipo_resultado"] = "ranking_top_clientes_por_tienda";
      res["periodo"] = QString("Del %1 al %2").arg(fechaI, fechaF);
      res["total_tiendas"] = desgloseTiendas.size();
      res["desglose_por_tienda"] = desgloseTiendas;
      return res;
    }

    // Consultamos directamente tickets_nube / tickets (mucho más rápido que
    // vista_ventas_detalladas) para listar clientes del periodo o ranking.
    QString whereFiltro =
        "WHERE t.fecha >= :f1 AND t.fecha <= :f2 AND t.cliente > 1 ";
    if (esNube && idTiendaFiltro > 0) {
      whereFiltro += "AND t.id_tienda = :idTienda ";
    }

    int totalClientesPeriodo = 0;
    {
      QSqlQuery qCnt(db);
      QString sqlCnt =
          QString("SELECT COUNT(DISTINCT t.cliente) FROM %1 t %2")
              .arg(esNube ? "tickets_nube" : "tickets", whereFiltro);
      qCnt.prepare(sqlCnt);
      qCnt.bindValue(":f1", fechaI);
      qCnt.bindValue(":f2", fechaF);
      if (esNube && idTiendaFiltro > 0)
        qCnt.bindValue(":idTienda", idTiendaFiltro);
      if (qCnt.exec() && qCnt.next()) {
        totalClientesPeriodo = qCnt.value(0).toInt();
      }
    }

    QSqlQuery q(db);
    QString orderByClause =
        esListadoPeriodo ? "ORDER BY MAX(t.fecha) DESC, volumen_compras DESC "
                         : "ORDER BY volumen_compras DESC ";
    QString sql;
    if (esNube) {
      sql = "SELECT c.idCliente as id_cliente, "
            "CONCAT(c.nombre, ' ', COALESCE(c.apellidos, '')) as cliente, "
            "COALESCE(c.telefono, '') as telefono, "
            "SUM(t.total) as volumen_compras, "
            "COUNT(DISTINCT CONCAT(t.id_tienda, '-', t.ticket)) as "
            "total_tickets, "
            "DATE_FORMAT(MAX(t.fecha), '%Y-%m-%d') as ultima_compra "
            "FROM tickets_nube t "
            "JOIN clientes c ON t.cliente = c.idCliente " +
            whereFiltro +
            "GROUP BY c.idCliente, c.nombre, c.apellidos, c.telefono " +
            orderByClause + "LIMIT :limite";
    } else {
      sql = "SELECT c.idCliente as id_cliente, "
            "CONCAT(c.nombre, ' ', COALESCE(c.apellidos, '')) as cliente, "
            "COALESCE(c.telefono, '') as telefono, "
            "SUM(t.total) as volumen_compras, "
            "COUNT(DISTINCT t.ticket) as total_tickets, "
            "DATE_FORMAT(MAX(t.fecha), '%Y-%m-%d') as ultima_compra "
            "FROM tickets t "
            "JOIN clientes c ON t.cliente = c.idCliente " +
            whereFiltro +
            "GROUP BY c.idCliente, c.nombre, c.apellidos, c.telefono " +
            orderByClause + "LIMIT :limite";
    }
    q.prepare(sql);
    q.bindValue(":f1", fechaI);
    q.bindValue(":f2", fechaF);
    if (esNube && idTiendaFiltro > 0)
      q.bindValue(":idTienda", idTiendaFiltro);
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
        item["ultima_compra"] = q.value("ultima_compra").toString();
        QString tel = q.value("telefono").toString().trimmed();
        item["telefono"] = !tel.isEmpty() ? tel : "No registrado";
        rankingArray.append(item);
      }
    }
    res["tipo_resultado"] = esListadoPeriodo
                                ? "listado_clientes_compras_periodo"
                                : "ranking_top_clientes_compras";
    res["periodo"] = QString("Del %1 al %2").arg(fechaI, fechaF);
    res["total_clientes_periodo"] = totalClientesPeriodo;
    res["clientes_mostrados"] = rankingArray.size();
    res["total_clientes"] =
        totalClientesPeriodo > 0 ? totalClientesPeriodo : rankingArray.size();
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


// Helpers locales para construir y vincular cláusulas IN (...) parametrizadas
// evitando concatenación directa de valores y posibles inyecciones SQL.
static QString crearPlaceholdersIn(const QString &prefijo, int cantidad) {
  QStringList placeholders;
  placeholders.reserve(cantidad);
  for (int i = 0; i < cantidad; ++i) {
    placeholders.append(QString(":%1_%2").arg(prefijo).arg(i));
  }
  return placeholders.join(",");
}

static void vincularListaIn(QSqlQuery &q, const QString &prefijo,
                            const QStringList &valores) {
  for (int i = 0; i < valores.size(); ++i) {
    q.bindValue(QString(":%1_%2").arg(prefijo).arg(i), valores.at(i));
  }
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

  const bool puedeVerCoste =
      !conf || !conf->permisos() || conf->permisos()->tiene("articulos.coste");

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

  // Corrección defensiva: si la IA confundió el nombre de una tienda con el
  // proveedor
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
        QSqlQuery qFiltroTmp(db);
        QString sqlFiltroTmp =
            QString(
                "SELECT DISTINCT idPedido FROM lineaspedido_tmp WHERE cod IN "
                "(%1) "
                "OR LOWER(descripcion) LIKE :desc ORDER BY id DESC LIMIT 50")
                .arg(crearPlaceholdersIn("codTmp", codigosArticulo.size()));
        qFiltroTmp.prepare(sqlFiltroTmp);
        vincularListaIn(qFiltroTmp, "codTmp", codigosArticulo);
        qFiltroTmp.bindValue(":desc", "%" + producto.toLower() + "%");
        if (qFiltroTmp.exec()) {
          while (qFiltroTmp.next()) {
            QString d = qFiltroTmp.value(0).toString().trimmed();
            if (!d.isEmpty() && !idsTmpMatching.contains(d))
              idsTmpMatching.append(d);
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
        sql += QString("AND (a.id IN (%1) OR a.npedido IN (%2)) ")
                   .arg(crearPlaceholdersIn("tmpId", idsTmpMatching.size()),
                        crearPlaceholdersIn("tmpPed", idsTmpMatching.size()));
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
      if (!idsTmpMatching.isEmpty()) {
        vincularListaIn(q, "tmpId", idsTmpMatching);
        vincularListaIn(q, "tmpPed", idsTmpMatching);
      }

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
                if (puedeVerCoste) {
                  lItem["precio_coste"] = QString::number(costo, 'f', 2) + " €";
                  if (desc > 0)
                    lItem["descuento_porcentaje"] =
                        QString::number(desc, 'f', 1) + " %";
                  lItem["base_imponible"] = QString::number(baseL, 'f', 2) + " €";
                }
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
          if (puedeVerCoste) {
            pedObj["base_imponible"] = QString::number(sumaBase, 'f', 2) + " €";
            pedObj["total_iva"] = QString::number(sumaIva, 'f', 2) + " €";
            pedObj["total_re"] = QString::number(sumaRe, 'f', 2) + " €";
            pedObj["total_pedido"] = QString::number(sumaTotal, 'f', 2) + " €";
          }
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
        QSqlQuery qFiltro(dbNube);
        QString sqlFiltro =
            QString("SELECT DISTINCT id_tienda, id_local, nDocumento FROM "
                    "lineaspedido_nube WHERE (cod IN (%1) "
                    "OR LOWER(descripcion) LIKE :desc) ")
                .arg(crearPlaceholdersIn("codNube", codigosArticulo.size()));
        if (idTiendaFiltro > 0) {
          sqlFiltro += QString("AND id_tienda = %1 ").arg(idTiendaFiltro);
        }
        sqlFiltro += "ORDER BY id_local DESC LIMIT 100";
        qFiltro.prepare(sqlFiltro);
        vincularListaIn(qFiltro, "codNube", codigosArticulo);
        qFiltro.bindValue(":desc", "%" + producto.toLower() + "%");
        if (qFiltro.exec()) {
          while (qFiltro.next()) {
            int tId = qFiltro.value("id_tienda").toInt();
            int lId = qFiltro.value("id_local").toInt();
            QString d = qFiltro.value("nDocumento").toString().trimmed();
            pedidosMatchingNube.append(qMakePair(tId, lId));
            if (!d.isEmpty() && !docsMatchingNube.contains(d)) {
              docsMatchingNube.append(d);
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
            orParts.append(
                QString("(p.npedido IN (%1) OR p.nFactura IN (%2))")
                    .arg(crearPlaceholdersIn("docPedNube",
                                             docsMatchingNube.size()),
                         crearPlaceholdersIn("docFacNube",
                                             docsMatchingNube.size())));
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
        if (!docsMatchingNube.isEmpty()) {
          vincularListaIn(q, "docPedNube", docsMatchingNube);
          vincularListaIn(q, "docFacNube", docsMatchingNube);
        }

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
                    if (puedeVerCoste) {
                      lItem["precio_coste"] =
                          QString::number(costo, 'f', 2) + " €";
                      if (desc > 0)
                        lItem["descuento_porcentaje"] =
                            QString::number(desc, 'f', 1) + " %";
                      lItem["base_imponible"] =
                          QString::number(baseL, 'f', 2) + " €";
                    }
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
            if (puedeVerCoste) {
              pedObj["base_imponible"] = QString::number(basePed, 'f', 2) + " €";
              pedObj["total_iva"] = QString::number(ivaPed, 'f', 2) + " €";
              pedObj["total_re"] = QString::number(rePed, 'f', 2) + " €";
              pedObj["total_pedido"] = QString::number(totalPed, 'f', 2) + " €";
            }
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
          QSqlQuery qFiltro(db);
          QString sqlFiltro =
              QString(
                  "SELECT DISTINCT nDocumento FROM lineaspedido WHERE cod IN "
                  "(%1) "
                  "OR LOWER(descripcion) LIKE :desc ORDER BY id DESC LIMIT 50")
                  .arg(crearPlaceholdersIn("codLoc", codigosArticulo.size()));
          qFiltro.prepare(sqlFiltro);
          vincularListaIn(qFiltro, "codLoc", codigosArticulo);
          qFiltro.bindValue(":desc", "%" + producto.toLower() + "%");
          if (qFiltro.exec()) {
            while (qFiltro.next()) {
              QString d = qFiltro.value(0).toString().trimmed();
              if (!d.isEmpty() && !docsMatching.contains(d))
                docsMatching.append(d);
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
          sql += QString("AND (p.npedido IN (%1) OR p.nFactura IN (%2) OR p.id "
                         "IN (%3)) ")
                     .arg(crearPlaceholdersIn("docPedLoc", docsMatching.size()),
                          crearPlaceholdersIn("docFacLoc", docsMatching.size()),
                          crearPlaceholdersIn("docIdLoc", docsMatching.size()));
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
        if (!docsMatching.isEmpty()) {
          vincularListaIn(q, "docPedLoc", docsMatching);
          vincularListaIn(q, "docFacLoc", docsMatching);
          vincularListaIn(q, "docIdLoc", docsMatching);
        }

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
                    if (puedeVerCoste) {
                      lItem["precio_coste"] =
                          QString::number(costo, 'f', 2) + " €";
                      if (desc > 0)
                        lItem["descuento_porcentaje"] =
                            QString::number(desc, 'f', 1) + " %";
                      lItem["base_imponible"] =
                          QString::number(baseL, 'f', 2) + " €";
                    }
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
            if (puedeVerCoste) {
              pedObj["base_imponible"] = QString::number(basePed, 'f', 2) + " €";
              pedObj["total_iva"] = QString::number(ivaPed, 'f', 2) + " €";
              pedObj["total_re"] = QString::number(rePed, 'f', 2) + " €";
              pedObj["total_pedido"] = QString::number(totalPed, 'f', 2) + " €";
            }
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
  if (puedeVerCoste) {
    res["importe_total_acumulado"] =
        QString::number(importeTotalGlobal, 'f', 2) + " €";
  }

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

  const bool puedeVerCoste =
      !conf || !conf->permisos() || conf->permisos()->tiene("articulos.coste");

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

  // Corrección defensiva: si la IA confundió el nombre de una tienda con el
  // proveedor
  if (!proveedor.isEmpty()) {
    if (!detectarNombreTiendaEnTexto(proveedor).isEmpty()) {
      if (tiendaFiltro.isEmpty() || tiendaFiltro == "todas") {
        tiendaFiltro = proveedor;
      }
      proveedor.clear();
    }
  }

  // Si no se busca un artículo ni un documento concreto, delegar a
  // toolConsultarPedidos para devolver el listado completo de cabeceras de
  // facturas/pedidos agrupados por documento y tienda.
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
      sql += QString("AND (lp.cod IN (%1) ")
                 .arg(crearPlaceholdersIn("codRelNube",
                                          codigosRelacionados.size()));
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
    if (!codigosRelacionados.isEmpty()) {
      vincularListaIn(q, "codRelNube", codigosRelacionados);
    }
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
        sql += QString("AND (lp.cod IN (%1) ")
                   .arg(crearPlaceholdersIn("codRelLoc",
                                            codigosRelacionados.size()));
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

      if (!codigosRelacionados.isEmpty()) {
        vincularListaIn(q, "codRelLoc", codigosRelacionados);
      }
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
        sqlOtros += QString("AND lp.cod IN (%1) ")
                        .arg(crearPlaceholdersIn("codAltNube",
                                                 codigosRelacionados.size()));
      } else if (!producto.isEmpty()) {
        sqlOtros += "AND LOWER(lp.descripcion) LIKE :desc ";
      }
      sqlOtros += "LIMIT 5";
      QSqlQuery qOtros(dbNube);
      qOtros.prepare(sqlOtros);
      if (!codigosRelacionados.isEmpty()) {
        vincularListaIn(qOtros, "codAltNube", codigosRelacionados);
      } else if (!producto.isEmpty()) {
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
          sqlOtros += QString("AND lp.cod IN (%1) ")
                          .arg(crearPlaceholdersIn("codAltLoc",
                                                   codigosRelacionados.size()));
        } else if (!producto.isEmpty()) {
          sqlOtros += "AND LOWER(lp.descripcion) LIKE :desc ";
        }
        sqlOtros += "LIMIT 5";

        QSqlQuery qOtros(db);
        qOtros.prepare(sqlOtros);
        if (!codigosRelacionados.isEmpty()) {
          vincularListaIn(qOtros, "codAltLoc", codigosRelacionados);
        } else if (!producto.isEmpty()) {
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
 * @brief Consulta encargos de clientes directamente en la base de datos local
 * y/o remota de cada tienda. No requiere tabla en la nube; conecta puntualmente
 * a las tiendas accesibles en red.
 */
QJsonObject
AsistenteIA::toolConsultarEncargosClientes(const QJsonObject &args) {
  QJsonObject res;

  if (conf && conf->permisos() && !conf->permisos()->tiene("clientes") &&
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
      if (qT.exec("SELECT id, nombre, ip, puerto, baseDatos, usuario, "
                  "password, ssl_ca FROM tiendas ORDER BY id")) {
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
          createConnection(t.ip, t.puerto, t.bd, t.usuario, t.password, tmpConn,
                           t.sslCa)) {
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
          "COALESCE(e.notas, '') AS notas, COALESCE(e.empleado, '') AS "
          "empleado, "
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
      bool cliEsNum = false;
      const int cliIdNum = clienteFiltro.toInt(&cliEsNum);
      if (!clienteFiltro.isEmpty()) {
        if (cliEsNum && cliIdNum > 0) {
          sql += "AND (c.nombre LIKE :cli OR c.apellidos LIKE :cli OR c.telefono "
                 "LIKE :cli OR e.id_cliente = :cliId) ";
        } else {
          sql += "AND (c.nombre LIKE :cli OR c.apellidos LIKE :cli OR c.telefono "
                 "LIKE :cli) ";
        }
      }
      if (!productoFiltro.isEmpty()) {
        sql +=
            "AND (e.cod_articulo LIKE :prod OR a.descripcion LIKE :prod OR "
            "EXISTS (SELECT 1 FROM encargos_lineas el WHERE el.id_encargo = "
            "e.id_encargo "
            "AND (el.cod_articulo LIKE :prod OR el.descripcion LIKE :prod))) ";
      }

      sql +=
          QString("ORDER BY e.fecha_encargo DESC, e.id_encargo DESC LIMIT %1")
              .arg(limite);

      QSqlQuery q(dbT);
      q.prepare(sql);
      if (!fechaInicio.isEmpty())
        q.bindValue(":fi", fechaInicio);
      if (!fechaFin.isEmpty())
        q.bindValue(":ff", fechaFin);
      if (!clienteFiltro.isEmpty()) {
        q.bindValue(":cli", "%" + clienteFiltro + "%");
        if (cliEsNum && cliIdNum > 0) {
          q.bindValue(":cliId", cliIdNum);
        }
      }
      if (!productoFiltro.isEmpty()) {
        q.bindValue(":prod", "%" + productoFiltro + "%");
      }

      if (q.exec()) {
        while (q.next()) {
          int idEnc = q.value("id_encargo").toInt();
          QString nomCli = (q.value("cli_nombre").toString() + " " +
                            q.value("cli_apellidos").toString())
                               .trimmed();
          if (nomCli.isEmpty()) {
            nomCli = QString("Cliente #%1").arg(q.value("id_cliente").toInt());
          }

          QJsonArray lineasArr;
          QSqlQuery qLin(dbT);
          qLin.prepare("SELECT cod_articulo, descripcion, cantidad, pvp FROM "
                       "encargos_lineas WHERE id_encargo = ? ORDER BY id ASC");
          qLin.addBindValue(idEnc);
          if (qLin.exec()) {
            while (qLin.next()) {
              QJsonObject lObj;
              lObj["codigo"] = qLin.value("cod_articulo").toString();
              lObj["descripcion"] = qLin.value("descripcion").toString();
              lObj["cantidad"] = qLin.value("cantidad").toInt();
              lObj["pvp"] =
                  QString::number(qLin.value("pvp").toDouble(), 'f', 2) + " €";
              lineasArr.append(lObj);
            }
          }

          // Fallback si el encargo antiguo se guardó solo en cabecera sin
          // líneas en encargos_lineas
          if (lineasArr.isEmpty()) {
            QJsonObject lObj;
            lObj["codigo"] = q.value("cod_articulo").toString();
            QString descArt = q.value("art_desc").toString().trimmed();
            lObj["descripcion"] = descArt.isEmpty()
                                      ? q.value("cod_articulo").toString()
                                      : descArt;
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
          encObj["anticipo"] =
              QString::number(q.value("anticipo").toDouble(), 'f', 2) + " €";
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

          ordenados.append(
              qMakePair(q.value("fecha_orden").toString(), encObj));
          countTienda++;
        }
      } else {
        qWarning() << "toolConsultarEncargosClientes SQL Error (" << t.nombre
                   << "):" << q.lastError().text();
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

  std::sort(
      ordenados.begin(), ordenados.end(),
      [](const QPair<QString, QJsonObject> &a,
         const QPair<QString, QJsonObject> &b) { return a.first > b.first; });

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
 * @brief Consulta facturas de proveedores en la nube (facturas_nube) o en local
 * (facturas), con filtros de pago, vencimiento, proveedor, número de factura o
 * importe, y KPIs acumulados.
 */
QJsonObject
AsistenteIA::toolConsultarFacturasProveedores(const QJsonObject &args) {
  QJsonObject res;

  if (conf && conf->permisos() && !conf->permisos()->tiene("facturas") &&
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

  // Si el estado viene vacío y no se busca una factura concreta por nº/importe,
  // inferir intención del mensaje
  if (estadoFiltro.isEmpty()) {
    QString ctx = obtenerUltimoTextoUsuario().toLower();
    if (ctx.contains("vencid")) {
      estadoFiltro = "vencidas";
    } else if (ctx.contains("pendient") || ctx.contains("sin pagar") ||
               ctx.contains("por pagar") || ctx.contains("faltan") ||
               ctx.contains("debo")) {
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

  QSqlDatabase db = usarNube
                        ? QSqlDatabase::database(SyncManager::CONEXION_NUBE)
                        : obtenerBaseDatos();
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
    condiciones << "f.pagada = 0 AND f.vencimiento >= CURDATE() AND "
                   "f.vencimiento <= DATE_ADD(CURDATE(), INTERVAL 7 DAY)";
  } else if (estadoFiltro.contains("30")) {
    condiciones << "f.pagada = 0 AND f.vencimiento >= CURDATE() AND "
                   "f.vencimiento <= DATE_ADD(CURDATE(), INTERVAL 30 DAY)";
  }

  QString colFecha =
      (filtrarPor == "vencimiento") ? "f.vencimiento" : "f.fechaFactura";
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
    condiciones
        << "(ABS(f.total - :imp) < 0.02 OR ABS(f.totalBase - :imp) < 0.02)";
  }

  QString whereClause =
      condiciones.isEmpty() ? "" : ("WHERE " + condiciones.join(" AND "));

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
  QString sqlAgg =
      QString("SELECT %1, "
              "COUNT(*) AS n_total, COALESCE(SUM(f.total), 0) AS imp_total, "
              "SUM(CASE WHEN f.pagada = 0 THEN 1 ELSE 0 END) AS n_pend, "
              "COALESCE(SUM(CASE WHEN f.pagada = 0 THEN f.total ELSE 0 END), "
              "0) AS imp_pend, "
              "SUM(CASE WHEN f.pagada = 0 AND f.vencimiento < CURDATE() THEN 1 "
              "ELSE 0 END) AS n_venc, "
              "COALESCE(SUM(CASE WHEN f.pagada = 0 AND f.vencimiento < "
              "CURDATE() THEN f.total ELSE 0 END), 0) AS imp_venc, "
              "SUM(CASE WHEN f.pagada = 0 AND f.vencimiento >= CURDATE() AND "
              "f.vencimiento <= DATE_ADD(CURDATE(), INTERVAL 7 DAY) THEN 1 "
              "ELSE 0 END) AS n_p7, "
              "COALESCE(SUM(CASE WHEN f.pagada = 0 AND f.vencimiento >= "
              "CURDATE() AND f.vencimiento <= DATE_ADD(CURDATE(), INTERVAL 7 "
              "DAY) THEN f.total ELSE 0 END), 0) AS imp_p7, "
              "SUM(CASE WHEN f.pagada = 1 THEN 1 ELSE 0 END) AS n_pag, "
              "COALESCE(SUM(CASE WHEN f.pagada = 1 THEN f.total ELSE 0 END), "
              "0) AS imp_pag "
              "FROM %2 f "
              "LEFT JOIN proveedores p ON f.idProveedor = p.idProveedor "
              "%3 "
              "%4 %5")
          .arg(usarNube ? "f.id_tienda, COALESCE(t.nombre, CONCAT('Tienda ', "
                          "f.id_tienda)) AS nombre_tienda"
                        : "0 AS id_tienda, 'Tienda Local' AS nombre_tienda",
               tabla,
               usarNube ? "LEFT JOIN tiendas t ON f.id_tienda = t.id" : "",
               whereClause,
               usarNube ? "GROUP BY f.id_tienda, t.nombre ORDER BY f.id_tienda"
                        : "");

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

      totDocs += nT;
      sumDocs += sT;
      totPend += nP;
      sumPend += sP;
      totVenc += nV;
      sumVenc += sV;
      totP7 += n7;
      sumP7 += s7;
      totPag += nG;
      sumPag += sG;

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
    qWarning() << "toolConsultarFacturasProveedores Agg Error:"
               << qAgg.lastError().text();
    res["error"] = "Error al consultar facturas: " + qAgg.lastError().text();
    return res;
  }

  // 2. Consulta detallada de facturas con límite
  bool ordenarPorVto =
      estadoFiltro.contains("pendient") || estadoFiltro.contains("vencid") ||
      estadoFiltro.contains("7") || estadoFiltro.contains("30") ||
      filtrarPor == "vencimiento";
  QString orderBy = ordenarPorVto
                        ? "ORDER BY f.vencimiento ASC, f.fechaFactura DESC"
                        : "ORDER BY f.fechaFactura DESC, f.idProveedor ASC";

  QString sqlDet =
      QString("SELECT f.nFactura, DATE_FORMAT(f.fechaFactura, '%Y-%m-%d') AS "
              "fecha_str, "
              "DATE_FORMAT(f.vencimiento, '%Y-%m-%d') AS vto_str, "
              "DATEDIFF(f.vencimiento, CURDATE()) AS dias_vto, "
              "f.totalBase, f.totalIva, f.totalRe, f.total, f.pagada, "
              "COALESCE(f.notas, '') AS notas, "
              "COALESCE(p.nombre, CONCAT('Proveedor #', f.idProveedor)) AS "
              "proveedor_nombre, "
              "%1 "
              "FROM %2 f "
              "LEFT JOIN proveedores p ON f.idProveedor = p.idProveedor "
              "%3 %4 %5 LIMIT %6")
          .arg(usarNube ? "COALESCE(t.nombre, CONCAT('Tienda ', f.id_tienda)) "
                          "AS tienda_nombre"
                        : "'Tienda Local' AS tienda_nombre",
               tabla,
               usarNube ? "LEFT JOIN tiendas t ON f.id_tienda = t.id" : "",
               whereClause, orderBy)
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
      fObj["base"] =
          QString::number(qDet.value("totalBase").toDouble(), 'f', 2) + " €";
      fObj["iva"] =
          QString::number(qDet.value("totalIva").toDouble(), 'f', 2) + " €";
      fObj["re"] =
          QString::number(qDet.value("totalRe").toDouble(), 'f', 2) + " €";
      fObj["total"] =
          QString::number(qDet.value("total").toDouble(), 'f', 2) + " €";
      fObj["pagada"] = (pagada == 1);
      fObj["estado_pago"] = estadoPago;
      QString notas = qDet.value("notas").toString().trimmed();
      if (!notas.isEmpty()) {
        fObj["notas"] = notas;
      }
      facturasArr.append(fObj);
    }
  } else {
    qWarning() << "toolConsultarFacturasProveedores Det Error:"
               << qDet.lastError().text();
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
  resumenGlobal["importe_proximos_7_dias"] =
      QString::number(sumP7, 'f', 2) + " €";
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


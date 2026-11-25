#include "imprimirfacturaproveedor.h"
#include "syncmanager.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMarginsF>
#include <QPageLayout>
#include <QPageSize>
#include <QPrinter>
#include <QProcess>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QTextDocument>

/**
 * @brief Genera e imprime en formato PDF una factura o albarán de proveedor.
 *
 * Determina automáticamente si el documento corresponde a una Factura o a un
 * Albarán, obtiene el nombre legible de la tienda y del proveedor, y maqueta
 * las líneas de compra en un diseño HTML para imprimir con QPrinter en
 * orientación apaisada (Landscape).
 *
 * @param tienda Nombre de la tienda o conexión. Si es "DB" o está vacío, se
 * resuelve con el nombre real.
 * @param cabecera Lista con datos del encabezado si provienen de la vista de
 * tabla.
 * @param idFactura Identificador o número del documento (nFactura).
 * @param tipoDoc Tipo de documento explícito ("facturas", "albaranes" o vacío
 * para autodetección).
 */
imprimirFacturaProveedor::imprimirFacturaProveedor(QString tienda,
                                                   QStringList cabecera,
                                                   QString idFactura,
                                                   QString tipoDoc) {
  // 1. Resolver el nombre real de la tienda y si la consulta apunta a la nube ("NUBE:<idTienda>:<nombre>")
  bool esModoNube = tienda.startsWith("NUBE:");
  int idTiendaNube = 0;
  QString nombreTienda = tienda;
  QString connConsulta = conf ? conf->getConexionLocal() : "DB";

  if (esModoNube) {
    QStringList partes = tienda.split(':');
    if (partes.size() >= 2) {
      idTiendaNube = partes.at(1).toInt();
    }
    nombreTienda = (partes.size() >= 3 && !partes.at(2).trimmed().isEmpty())
                       ? partes.at(2).trimmed()
                       : QString("Tienda %1").arg(idTiendaNube);
    if (QSqlDatabase::contains(SyncManager::CONEXION_NUBE) &&
        QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen()) {
      connConsulta = SyncManager::CONEXION_NUBE;
    } else {
      esModoNube = false;
    }
  } else if (nombreTienda.isEmpty() || nombreTienda == "DB" ||
             (conf && nombreTienda == conf->getConexionLocal())) {
    nombreTienda = base.nombreConexionLocal();
    if (nombreTienda.isEmpty() || nombreTienda == "DB") {
      nombreTienda = "Tienda";
    }
  }

  // 2. Determinar si el documento es un Albarán o una Factura
  QSqlDatabase db = QSqlDatabase::database(connConsulta);
  QString tablaFacturas = esModoNube ? "facturas_nube" : "facturas";
  QString tablaAlbaranes = esModoNube ? "albaranes_nube" : "albaranes";
  QString tablaLineas = esModoNube ? "lineaspedido_nube" : "lineaspedido";
  QString tablaPedidos = esModoNube ? "pedidos_nube" : "pedidos";

  bool esAlbaran = (tipoDoc.toLower() == "albaranes");
  bool esFactura = (tipoDoc.toLower() == "facturas");

  if (!esAlbaran && !esFactura) {
    // Consultar primero si existe en la tabla de facturas
    QSqlQuery qCheck(db);
    if (esModoNube) {
      qCheck.prepare(QString("SELECT COUNT(*) FROM %1 WHERE nFactura = ? AND id_tienda = ?").arg(tablaFacturas));
      qCheck.bindValue(0, idFactura);
      qCheck.bindValue(1, idTiendaNube);
    } else {
      qCheck.prepare(QString("SELECT COUNT(*) FROM %1 WHERE nFactura = ?").arg(tablaFacturas));
      qCheck.bindValue(0, idFactura);
    }
    if (qCheck.exec() && qCheck.next() && qCheck.value(0).toInt() > 0) {
      esFactura = true;
    } else {
      // Si no está en facturas, comprobar si reside en albaranes
      if (esModoNube) {
        qCheck.prepare(QString("SELECT COUNT(*) FROM %1 WHERE nFactura = ? AND id_tienda = ?").arg(tablaAlbaranes));
        qCheck.bindValue(0, idFactura);
        qCheck.bindValue(1, idTiendaNube);
      } else {
        qCheck.prepare(QString("SELECT COUNT(*) FROM %1 WHERE nFactura = ?").arg(tablaAlbaranes));
        qCheck.bindValue(0, idFactura);
      }
      if (qCheck.exec() && qCheck.next() && qCheck.value(0).toInt() > 0) {
        esAlbaran = true;
      } else {
        esFactura = true; // Valor predeterminado
      }
    }
  }

  // 3. Obtener los datos del encabezado (Nº doc, fecha, proveedor, totales y
  // vencimiento/estado)
  QString nDoc = idFactura;
  QString fechaDoc = "";
  QString nombreProveedor = "";
  QString idProveedorStr = "";
  QString baseImp = "0.00";
  QString ivaTotal = "0.00";
  QString reTotal = "0.00";
  QString totalDoc = "0.00";
  QString colExtra =
      "-"; // Vencimiento en facturas o Estado de facturación en albaranes

  if (!cabecera.isEmpty()) {
    // Datos provistos desde VerFacturas
    if (cabecera.size() > 0)
      nDoc = cabecera.at(0);
    if (cabecera.size() > 1)
      fechaDoc = cabecera.at(1);
    if (cabecera.size() > 2)
      nombreProveedor = cabecera.at(2);
    if (cabecera.size() > 3)
      baseImp = cabecera.at(3);
    if (cabecera.size() > 4)
      ivaTotal = cabecera.at(4);
    if (cabecera.size() > 5)
      reTotal = cabecera.at(5);
    if (cabecera.size() > 6)
      totalDoc = cabecera.at(6);

    if (esAlbaran) {
      if (cabecera.size() > 7) {
        QString fac = cabecera.at(7).trimmed();
        if (fac == "1" || (!fac.isEmpty() && fac != "0")) {
          colExtra =
              (fac == "1") ? "Facturado" : QString("Facturado (%1)").arg(fac);
        } else {
          colExtra = "Pendiente";
        }
      }
    } else {
      if (cabecera.size() > 7)
        colExtra = cabecera.at(7);
    }
  }

  // Si los datos vinieron vacíos (ej. llamado desde artículos o doble clic
  // directo), consultar la BD
  if (fechaDoc.isEmpty() || nombreProveedor.isEmpty() ||
      nombreProveedor == "0") {
    if (esAlbaran) {
      QSqlQuery qAlb(db);
      QString sqlAlb = QString("SELECT nFactura, DATE_FORMAT(fechaFactura, '%Y-%m-%d') AS fecha_str, "
                               "idProveedor, totalBase, totalIva, totalRe, total, facturada, idFactura "
                               "FROM %1 WHERE nFactura = ?").arg(tablaAlbaranes);
      if (esModoNube) {
        sqlAlb += " AND id_tienda = ?";
      }
      qAlb.prepare(sqlAlb);
      qAlb.bindValue(0, idFactura);
      if (esModoNube) {
        qAlb.bindValue(1, idTiendaNube);
      }
      if (qAlb.exec() && qAlb.next()) {
        nDoc = qAlb.value("nFactura").toString();
        fechaDoc = qAlb.value("fecha_str").toString();
        nombreProveedor = base.nombreProveedor(qAlb.value("idProveedor").toString(), connConsulta);
        baseImp = QString::number(qAlb.value("totalBase").toDouble(), 'f', 2);
        ivaTotal = QString::number(qAlb.value("totalIva").toDouble(), 'f', 2);
        reTotal = QString::number(qAlb.value("totalRe").toDouble(), 'f', 2);
        totalDoc = QString::number(qAlb.value("total").toDouble(), 'f', 2);
        QString idFacAsoc = qAlb.value("idFactura").toString().trimmed();
        int fact = qAlb.value("facturada").toInt();
        if (!idFacAsoc.isEmpty() && idFacAsoc != "0") {
          colExtra = QString("Facturado (%1)").arg(idFacAsoc);
        } else if (fact == 1) {
          colExtra = "Facturado";
        } else {
          colExtra = "Pendiente";
        }
      }
    } else {
      QSqlQuery qFac(db);
      QString sqlFac = QString("SELECT nFactura, DATE_FORMAT(fechaFactura, '%Y-%m-%d') AS fecha_str, "
                               "idProveedor, totalBase, totalIva, totalRe, total, "
                               "DATE_FORMAT(vencimiento, '%Y-%m-%d') AS vencimiento_str "
                               "FROM %1 WHERE nFactura = ?").arg(tablaFacturas);
      if (esModoNube) {
        sqlFac += " AND id_tienda = ?";
      }
      qFac.prepare(sqlFac);
      qFac.bindValue(0, idFactura);
      if (esModoNube) {
        qFac.bindValue(1, idTiendaNube);
      }
      if (qFac.exec() && qFac.next()) {
        nDoc = qFac.value("nFactura").toString();
        fechaDoc = qFac.value("fecha_str").toString();
        nombreProveedor = base.nombreProveedor(qFac.value("idProveedor").toString(), connConsulta);
        baseImp = QString::number(qFac.value("totalBase").toDouble(), 'f', 2);
        ivaTotal = QString::number(qFac.value("totalIva").toDouble(), 'f', 2);
        reTotal = QString::number(qFac.value("totalRe").toDouble(), 'f', 2);
        totalDoc = QString::number(qFac.value("total").toDouble(), 'f', 2);
        colExtra = qFac.value("vencimiento_str").toString();
      }
    }

    // Si aún no se encontró, fallback en la tabla de pedidos
    if (fechaDoc.isEmpty()) {
      QSqlQuery qPed(db);
      QString sqlPed = QString("SELECT npedido, DATE_FORMAT(fechaPedido, '%Y-%m-%d') AS fecha_str, "
                               "idProveedor, totalBase, totalIva, totalRe, total "
                               "FROM %1 WHERE npedido = ?").arg(tablaPedidos);
      if (esModoNube) {
        sqlPed += " AND id_tienda = ?";
      }
      qPed.prepare(sqlPed);
      qPed.bindValue(0, idFactura);
      if (esModoNube) {
        qPed.bindValue(1, idTiendaNube);
      }
      if (qPed.exec() && qPed.next()) {
        nDoc = qPed.value("npedido").toString();
        fechaDoc = qPed.value("fecha_str").toString();
        nombreProveedor = base.nombreProveedor(qPed.value("idProveedor").toString(), connConsulta);
        baseImp = QString::number(qPed.value("totalBase").toDouble(), 'f', 2);
        ivaTotal = QString::number(qPed.value("totalIva").toDouble(), 'f', 2);
        reTotal = QString::number(qPed.value("totalRe").toDouble(), 'f', 2);
        totalDoc = QString::number(qPed.value("total").toDouble(), 'f', 2);
        colExtra = "-";
      }
    }
  }

  // Si aún no tenemos proveedor, intentar resolverlo desde las líneas
  if (nombreProveedor.isEmpty() || nombreProveedor == "0") {
    QSqlQuery qProv(db);
    if (esModoNube) {
      qProv.prepare(QString("SELECT idProveedor FROM %1 WHERE nDocumento = ? AND id_tienda = ? LIMIT 1").arg(tablaLineas));
      qProv.bindValue(0, idFactura);
      qProv.bindValue(1, idTiendaNube);
    } else {
      qProv.prepare(QString("SELECT idProveedor FROM %1 WHERE nDocumento = ? LIMIT 1").arg(tablaLineas));
      qProv.bindValue(0, idFactura);
    }
    if (qProv.exec() && qProv.next()) {
      nombreProveedor = base.nombreProveedor(qProv.value(0).toString(), connConsulta);
    }
  }

  // Resolver idProveedorStr para filtrar con precisión albaranes y líneas del
  // mismo proveedor
  if (!nombreProveedor.isEmpty() && nombreProveedor != "0") {
    idProveedorStr = base.idProveedor(nombreProveedor, connConsulta);
  }
  if (idProveedorStr.isEmpty() || idProveedorStr == "0") {
    QSqlQuery qProvDoc(db);
    QString tablaDoc = esAlbaran ? tablaAlbaranes : tablaFacturas;
    if (esModoNube) {
      qProvDoc.prepare(QString("SELECT idProveedor FROM %1 WHERE nFactura = ? AND id_tienda = ? LIMIT 1").arg(tablaDoc));
      qProvDoc.bindValue(0, nDoc);
      qProvDoc.bindValue(1, idTiendaNube);
    } else {
      qProvDoc.prepare(QString("SELECT idProveedor FROM %1 WHERE nFactura = ? LIMIT 1").arg(tablaDoc));
      qProvDoc.bindValue(0, nDoc);
    }
    if (qProvDoc.exec() && qProvDoc.next()) {
      idProveedorStr = qProvDoc.value(0).toString();
    }
  }

  // 4. Generar el contenido HTML estructurado
  QString tituloDocumento =
      esAlbaran ? "ALBARÁN DE PROVEEDOR" : "FACTURA DE PROVEEDOR";
  QString etiquetaNDoc = esAlbaran ? "Nº Albarán" : "Nº Factura";
  QString etiquetaColExtra = esAlbaran ? "Estado Factura" : "Vencimiento";

  QString html;
  html +=
      "<!DOCTYPE html>\n"
      "<HTML>\n"
      "<HEAD>\n"
      "<TITLE>" +
      tituloDocumento +
      "</TITLE>\n"
      "<meta charset='UTF-8'>\n"
      "<style>\n"
      "body { font-family: Arial, sans-serif; font-size: 9pt; color: #333; "
      "margin: 15px; }\n"
      ".header { text-align: center; padding: 10px; border-bottom: 2px solid "
      "#2c3e50; margin-bottom: 15px; }\n"
      "h2 { color: #2c3e50; margin: 3px 0; font-size: 16pt; text-transform: "
      "uppercase; }\n"
      ".tienda-title { font-size: 13pt; font-weight: bold; color: #555; "
      "margin-top: 4px; }\n"
      "table { width: 100%; border-collapse: collapse; margin-top: 10px; }\n"
      "th { background-color: #2c3e50; color: white; padding: 6px; font-size: "
      "8pt; text-align: center; }\n"
      "td { border: 1px solid #ccc; padding: 5px; text-align: center; "
      "font-size: 8pt; }\n"
      ".text-left { text-align: left; }\n"
      ".text-right { text-align: right; }\n"
      ".table-cabecera td { background-color: #f8f9fa; font-weight: 500; }\n"
      ".albaran-header { background-color: #e9ecef; border-left: 4px solid "
      "#2c3e50; padding: 6px 10px; margin-top: 14px; margin-bottom: 2px; "
      "font-weight: bold; font-size: 9pt; color: #2c3e50; }\n"
      ".albaran-table { margin-top: 2px; margin-bottom: 10px; }\n"
      "</style>\n"
      "</HEAD>\n"
      "<BODY>\n"
      "<div class='header'>\n"
      "  <h2>" +
      tituloDocumento +
      "</h2>\n"
      "  <div class='tienda-title'>" +
      nombreTienda +
      "</div>\n"
      "</div>\n"
      "<div class='container'>\n"
      "<table class='table-cabecera'>\n"
      "<thead>\n"
      "<tr>"
      "<th>" +
      etiquetaNDoc +
      "</th>"
      "<th>Fecha</th>"
      "<th>Proveedor</th>"
      "<th>Base</th>"
      "<th>IVA</th>"
      "<th>RE</th>"
      "<th>Total</th>"
      "<th>" +
      etiquetaColExtra +
      "</th>"
      "</tr>\n"
      "</thead>\n"
      "<tbody>\n"
      "<tr>"
      "<td>" +
      nDoc +
      "</td>"
      "<td>" +
      fechaDoc +
      "</td>"
      "<td>" +
      nombreProveedor +
      "</td>"
      "<td>" +
      baseImp +
      "</td>"
      "<td>" +
      ivaTotal +
      "</td>"
      "<td>" +
      reTotal +
      "</td>"
      "<td>" +
      totalDoc +
      "</td>"
      "<td>" +
      colExtra +
      "</td>"
      "</tr>\n"
      "</tbody>\n"
      "</table>\n"
      "</div>\n"
      "<div class='container'>\n";

  // Helper para renderizar una tabla de líneas de un documento concreto
  // (albarán o factura)
  auto renderTablaLineas = [&](const QString &docBuscar,
                               const QString &provFilter,
                               bool esTablaAlbaran) -> QString {
    QSqlQuery consulta(db);
    QString sqlLin = QString("SELECT cod, descripcion, cantidad, bonificacion, "
                             "DATE_FORMAT(fc, '%Y-%m-%d') AS fc_str, "
                             "costo, descuento1, tipoIva, totalbase, pvp "
                             "FROM %1 WHERE nDocumento = ?").arg(tablaLineas);
    int bindPos = 1;
    if (esModoNube) {
      sqlLin += " AND id_tienda = ?";
    }
    if (!provFilter.isEmpty() && provFilter != "0") {
      sqlLin += " AND idProveedor = ?";
    }
    sqlLin += esModoNube ? " ORDER BY id_local ASC" : " ORDER BY id ASC";
    consulta.prepare(sqlLin);
    consulta.bindValue(0, docBuscar);
    if (esModoNube) {
      consulta.bindValue(bindPos++, idTiendaNube);
    }
    if (!provFilter.isEmpty() && provFilter != "0") {
      consulta.bindValue(bindPos++, provFilter);
    }
    consulta.exec();

    QString tablaClass = esTablaAlbaran ? " class='albaran-table'" : "";
    QString tablaHtml =
        "<table" + tablaClass +
        ">\n"
        "<thead>\n"
        "<tr>"
        "<th style='width: 12%;'>COD</th>"
        "<th style='width: 32%; text-align: left;'>DESCRIPCIÓN</th>"
        "<th style='width: 6%;'>CANT</th>"
        "<th style='width: 5%;'>BON</th>"
        "<th style='width: 9%;'>CADUCIDAD</th>"
        "<th style='width: 7%;'>COSTO</th>"
        "<th style='width: 6%;'>DTO %</th>"
        "<th style='width: 6%;'>I.V.A.</th>"
        "<th style='width: 9%;'>TOTAL BASE</th>"
        "<th style='width: 8%;'>P.V.P.</th>"
        "</tr>\n"
        "</thead>\n"
        "<tbody>\n";

    int filas = 0;
    while (consulta.next()) {
      filas++;
      tablaHtml += "<tr class='table-primary'>";
      tablaHtml += "<td>" + consulta.value("cod").toString() + "</td>";
      tablaHtml += "<td class='text-left'>" +
                   consulta.value("descripcion").toString() + "</td>";
      tablaHtml += "<td>" + consulta.value("cantidad").toString() + "</td>";
      tablaHtml += "<td>" + consulta.value("bonificacion").toString() + "</td>";
      tablaHtml += "<td>" + consulta.value("fc_str").toString() + "</td>";
      tablaHtml += "<td>" +
                   QString::number(consulta.value("costo").toDouble(), 'f', 2) +
                   "</td>";
      tablaHtml +=
          "<td>" +
          QString::number(consulta.value("descuento1").toDouble(), 'f', 2) +
          "</td>";
      tablaHtml +=
          "<td>" +
          QString::number(consulta.value("tipoIva").toDouble(), 'f', 0) +
          "%</td>";
      tablaHtml +=
          "<td>" +
          QString::number(consulta.value("totalbase").toDouble(), 'f', 2) +
          "</td>";
      tablaHtml += "<td>" +
                   QString::number(consulta.value("pvp").toDouble(), 'f', 2) +
                   "</td>";
      tablaHtml += "</tr>\n";
    }
    if (filas == 0) {
      tablaHtml += "<tr><td colspan='10'>Sin líneas registradas</td></tr>\n";
    }

    tablaHtml += "</tbody>\n</table>\n";
    return tablaHtml;
  };

  // 5. Si es una factura, comprobar si agrupa albaranes para mostrarlos
  // desglosados uno a uno con sus líneas
  bool tieneAlbaranesAgrupados = false;
  if (!esAlbaran) {
    QSqlQuery qAlbs(db);
    QString sqlAlbs = QString("SELECT nFactura, DATE_FORMAT(fechaFactura, '%Y-%m-%d') AS fecha_str, "
                              "idProveedor, totalBase, totalIva, totalRe, total "
                              "FROM %1 WHERE idFactura = ?").arg(tablaAlbaranes);
    int bindPosAlb = 1;
    if (esModoNube) {
      sqlAlbs += " AND id_tienda = ?";
    }
    if (!idProveedorStr.isEmpty() && idProveedorStr != "0") {
      sqlAlbs += " AND idProveedor = ?";
    }
    sqlAlbs += esModoNube ? " ORDER BY fechaFactura ASC, id_local ASC" : " ORDER BY fechaFactura ASC, id ASC";
    qAlbs.prepare(sqlAlbs);
    qAlbs.bindValue(0, nDoc);
    if (esModoNube) {
      qAlbs.bindValue(bindPosAlb++, idTiendaNube);
    }
    if (!idProveedorStr.isEmpty() && idProveedorStr != "0") {
      qAlbs.bindValue(bindPosAlb++, idProveedorStr);
    }

    if (qAlbs.exec()) {
      // Si la factura también tuviese líneas directas propias, mostrarlas
      // primero
      QSqlQuery qDirectas(db);
      if (esModoNube) {
        qDirectas.prepare(QString("SELECT COUNT(*) FROM %1 WHERE nDocumento = ? AND id_tienda = ?").arg(tablaLineas));
        qDirectas.bindValue(0, nDoc);
        qDirectas.bindValue(1, idTiendaNube);
      } else {
        qDirectas.prepare(QString("SELECT COUNT(*) FROM %1 WHERE nDocumento = ?").arg(tablaLineas));
        qDirectas.bindValue(0, nDoc);
      }
      bool hayDirectas = (qDirectas.exec() && qDirectas.next() &&
                          qDirectas.value(0).toInt() > 0);

      while (qAlbs.next()) {
        if (!tieneAlbaranesAgrupados && hayDirectas) {
          html +=
              "<div class='albaran-header'>Líneas directas de Factura Nº: " +
              nDoc + "</div>\n";
          html += renderTablaLineas(nDoc, idProveedorStr, true);
        }
        tieneAlbaranesAgrupados = true;

        QString nAlb = qAlbs.value("nFactura").toString();
        QString fechaAlb = qAlbs.value("fecha_str").toString();
        QString provAlb = qAlbs.value("idProveedor").toString();
        QString baseAlb =
            QString::number(qAlbs.value("totalBase").toDouble(), 'f', 2);
        QString ivaAlb =
            QString::number(qAlbs.value("totalIva").toDouble(), 'f', 2);
        QString reAlb =
            QString::number(qAlbs.value("totalRe").toDouble(), 'f', 2);
        QString totAlb =
            QString::number(qAlbs.value("total").toDouble(), 'f', 2);

        html += QString("<div class='albaran-header'>"
                        "Albarán Nº: %1 &nbsp;|&nbsp; Fecha: %2 &nbsp;|&nbsp; "
                        "Base: %3 € &nbsp;|&nbsp; IVA: %4 € &nbsp;|&nbsp; RE: "
                        "%5 € &nbsp;|&nbsp; Total: %6 €"
                        "</div>\n")
                    .arg(nAlb, fechaAlb, baseAlb, ivaAlb, reAlb, totAlb);
        html += renderTablaLineas(nAlb, provAlb, true);
      }
    }
  }

  // Si es un albarán o una factura normal sin albaranes agrupados, mostrar su
  // tabla única de líneas
  if (!tieneAlbaranesAgrupados) {
    html += renderTablaLineas(nDoc, idProveedorStr, false);
  }

  html += "</div>\n"
          "</BODY>\n"
          "</HTML>";

  // 6. Configurar documento y renderizado PDF
  QTextDocument documento;
  documento.setHtml(html);

  QPrinter printer(QPrinter::HighResolution);
  printer.setOutputFormat(QPrinter::PdfFormat);
  printer.setPageOrientation(QPageLayout::Landscape);

  // Asegurar directorio documentos
  QString rutaDir = QCoreApplication::applicationDirPath() + "/documentos";
  QDir().mkpath(rutaDir);

  QString nombrePDF =
      esAlbaran ? "AlbaranProveedor.pdf" : "FacturaProveedor.pdf";
  QString rutaPDF = rutaDir + "/" + nombrePDF;
  printer.setOutputFileName(rutaPDF);

  // Formato de página A4 con márgenes de 10mm
  printer.setPageSize(QPageSize(QPageSize::A4));
  printer.setPageMargins(QMarginsF(10, 10, 10, 10));

  documento.print(&printer);

  // 7. Abrir el archivo PDF resultante con el visor predeterminado del sistema
  // operativo
  QProcess::startDetached("xdg-open", QStringList() << rutaPDF);
}

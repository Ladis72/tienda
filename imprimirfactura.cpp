#include "imprimirfactura.h"
#include <QCoreApplication>
#include <QDate>
#include <QFile>
#include <QMap>
#include <QPrinter>
#include <QProcess>
#include <QTextDocument>
#include "verifactuclass.h"

/**
 * @brief Constructor de ImprimirFactura.
 * 
 * Recupera los datos del ticket/factura desde la base de datos local
 * y genera el documento PDF formateado según el modelo profesional
 * adaptado a herbolario y a la identidad de la tienda emisora.
 * 
 * @param nTicket Número identificador del ticket o factura.
 * @param esSerieB Indica si pertenece a la serie B (ventas especiales exentas de QR tributario).
 * @param parent Objeto padre de Qt.
 */
ImprimirFactura::ImprimirFactura(QString nTicket, bool esSerieB, QObject *parent)
    : QObject(parent)
    , esSerieB(esSerieB)
{
    consultaTicket = base.datosTicket(conf->getConexionLocal(), nTicket);
    ticket = consultaTicket.value(0).toString();
    fecha = consultaTicket.value(3).toString();
    hora = consultaTicket.value(4).toString();
    total = consultaTicket.value(8).toString();
    idCliente = consultaTicket.value(2).toString();
    idVendedor = consultaTicket.value(1).toString();

    totalFactura = consultaTicket.value(8).toString();
    cliente = base.etiquetaCliente(idCliente);
    fPago = base.nombreFormaPago(consultaTicket.value(9).toString(), conf->getConexionLocal());

    consulta = base.consultarLineasTicket(conf->getConexionLocal(), ticket);

    facturaPDF();
}

/**
 * @brief Genera y abre el archivo Factura.pdf con el diseño profesional de herbolario (Modelo 3).
 * 
 * Incorpora:
 * - Cabecera con datos de la tienda, teléfono, WhatsApp y correo.
 * - Bloque intermedio equilibrado: Datos del Emisor (izq), Isotipo botánico central ampliado (centro),
 *   y Datos del Cliente (der).
 * - Tabla de artículos con líneas elegantes y formato claro.
 * - Desglose tributario oficial por tipos de IVA (4%, 10%, 21%).
 * - Cuadro de Total enmarcado en verde sobre fondo salvia suave para máxima legibilidad.
 * - Pie legal con QR tributario de Veri*Factu, cláusula de protección de datos (RGPD) y agradecimiento.
 */
void ImprimirFactura::facturaPDF()
{
    QTextDocument documento;

    // Plantilla HTML optimizada para el motor de renderizado de QTextDocument / QPrinter
    QString html = R"(
<html>
<head>
  <meta charset='utf-8'>
  <style>
    body {
      font-family: Arial, Helvetica, sans-serif;
      font-size: 9.5pt;
      color: #2b2d42;
      margin: 0;
      padding: 0;
    }
    table.header-bar {
      width: 100%;
      border-bottom: 2.5px solid #588157;
      padding-bottom: 8px;
      margin-bottom: 12px;
    }
    .store-title {
      font-size: 16.5pt;
      font-weight: bold;
      color: #344e41;
      letter-spacing: 0.8px;
    }
    .store-sub {
      font-size: 8.5pt;
      color: #588157;
      font-weight: bold;
      text-transform: uppercase;
      letter-spacing: 0.6px;
      margin-top: 2px;
    }
    .store-contact {
      font-size: 8.5pt;
      color: #4f5d47;
      margin-top: 4px;
      line-height: 1.35;
    }
    .doc-card {
      border: 1.5px solid #a3b18a;
      background-color: #f6f8f5;
      border-radius: 5px;
      padding: 9px 12px;
      text-align: right;
    }
    .doc-type {
      font-size: 13.5pt;
      font-weight: bold;
      color: #344e41;
      letter-spacing: 0.8px;
    }
    .doc-num {
      font-size: 10.5pt;
      font-weight: bold;
      color: #588157;
      margin: 2px 0;
    }
    .doc-detail {
      font-size: 8pt;
      color: #495057;
      line-height: 1.35;
    }
    
    table.middle-block {
      width: 100%;
      table-layout: fixed;
      margin-bottom: 14px;
    }
    .box-emisor {
      border-left: 3.5px solid #588157;
      background-color: #fafbfa;
      border-top: 1px solid #e3eade;
      border-right: 1px solid #e3eade;
      border-bottom: 1px solid #e3eade;
      border-radius: 0 4px 4px 0;
      padding: 9px 11px;
      font-size: 8.5pt;
      line-height: 1.4;
      overflow-wrap: break-word;
      word-wrap: break-word;
    }
    .box-cliente {
      border-right: 3.5px solid #588157;
      background-color: #fafbfa;
      border-top: 1px solid #e3eade;
      border-left: 1px solid #e3eade;
      border-bottom: 1px solid #e3eade;
      border-radius: 4px 0 0 4px;
      padding: 9px 11px;
      font-size: 8.5pt;
      line-height: 1.4;
      text-align: right;
      overflow-wrap: break-word;
      word-wrap: break-word;
    }
    .box-tag {
      font-size: 7.5pt;
      font-weight: bold;
      text-transform: uppercase;
      color: #588157;
      letter-spacing: 0.5px;
      margin-bottom: 4px;
    }
    
    table.lineas {
      width: 100%;
      border-collapse: collapse;
      margin-top: 6px;
      margin-bottom: 12px;
    }
    table.lineas th {
      background-color: #344e41;
      color: #ffffff;
      padding: 7px 8px;
      font-size: 8.5pt;
      font-weight: bold;
      text-align: right;
    }
    table.lineas th.col-desc { text-align: left; }
    table.lineas td {
      padding: 6px 8px;
      border-bottom: 1px solid #dde5d9;
      font-size: 8.5pt;
      text-align: right;
    }
    table.lineas td.col-desc { text-align: left; }
    table.lineas tr:nth-child(even) td { background-color: #f7f9f6; }
    
    table.tax-mini-table {
      width: 100%;
      border-collapse: collapse;
      font-size: 8pt;
    }
    table.tax-mini-table th {
      background-color: #f6f8f5;
      color: #344e41;
      padding: 5px 6px;
      border-bottom: 1.5px solid #a3b18a;
      text-align: right;
      font-weight: bold;
    }
    table.tax-mini-table td {
      padding: 5px 6px;
      border-bottom: 1px solid #e1e8dc;
      text-align: right;
    }
  </style>
</head>
<body>

  <!-- CABECERA DE LA TIENDA -->
  <table class="header-bar" cellpadding="0" cellspacing="0">
    <tr>
      <td style="width: 58%; vertical-align: top;">
        <div class="store-title">%NOMBRE_TIENDA%</div>
        <div class="store-sub">Dietética &bull; Alimentación Ecológica &bull; Salud Natural</div>
        <div class="store-contact">
          %DIRECCION_TIENDA% &bull; %CIUDAD_TIENDA%<br>
          %CONTACTO_TIENDA%
        </div>
      </td>
      <td style="width: 42%; vertical-align: top;">
        <div class="doc-card">
          <div class="doc-type">FACTURA</div>
          <div class="doc-num">Nº %NUM_FACTURA%</div>
          <div class="doc-detail">
            Fecha: <b>%FECHA%</b> &bull; Hora: <b>%HORA%</b><br>
            Forma de Pago: <b>%FORMA_PAGO%</b>
          </div>
        </div>
      </td>
    </tr>
  </table>

  <!-- SECCIÓN CENTRAL: EMISOR - LOGO HERBOLARIO CENTRAL MÁS GRANDE - CLIENTE -->
  <table class="middle-block" cellpadding="0" cellspacing="4">
    <tr>
      <td style="width: 37%; vertical-align: middle;">
        <div class="box-emisor">
          <div class="box-tag">Emisor del Documento</div>
          <b>%EMISOR_NOMBRE%</b><br>
          N.I.F.: <b>%EMISOR_NIF%</b><br>
          %DIRECCION_TIENDA%<br>
          %CIUDAD_TIENDA%
        </div>
      </td>
      <td style="width: 26%; vertical-align: middle; text-align: center;">
        <img src="%LOGO_SRC%" height="100" style="max-height: 105px; max-width: 140px;" alt="Logo Herbolario" />
      </td>
      <td style="width: 37%; vertical-align: middle;">
        <div class="box-cliente">
          <div class="box-tag">Cliente / Destinatario</div>
          %CLIENTE%
        </div>
      </td>
    </tr>
  </table>

  <!-- TABLA DE ARTÍCULOS -->
  <table class="lineas" cellpadding="0" cellspacing="0">
    <thead>
      <tr>
        <th style="width: 8%; text-align: center;">UDS</th>
        <th class="col-desc" style="width: 46%;">DESCRIPCIÓN DEL ARTÍCULO</th>
        <th style="width: 13%;">PRECIO</th>
        <th style="width: 9%;">DTO.</th>
        <th style="width: 10%;">IVA</th>
        <th style="width: 14%;">TOTAL</th>
      </tr>
    </thead>
    <tbody>
      %LINEAS%
    </tbody>
  </table>

  <!-- DESGLOSE FISCAL Y TOTAL BIEN DESTACADO Y VISIBLE (MODELO 3) -->
  <table style="width: 100%; margin-top: 6px;" cellpadding="0" cellspacing="6">
    <tr>
      <td style="width: 55%; vertical-align: top;">
        <div style="font-size: 8pt; font-weight: bold; color: #344e41; text-transform: uppercase; margin-bottom: 4px;">
          Desglose Tributario Oficial (IVA)
        </div>
        <table class="tax-mini-table">
          <thead>
            <tr>
              <th style="text-align: center;">TIPO</th>
              <th>BASE IMP.</th>
              <th>CUOTA IVA</th>
              <th>TOTAL</th>
            </tr>
          </thead>
          <tbody>
            %TABLA_DESGLOSE_IVA%
          </tbody>
        </table>
      </td>
      <td style="width: 45%; vertical-align: top;">
        <table style="width: 100%; font-size: 8.5pt; margin-bottom: 6px;">
          <tr>
            <td style="text-align: right; color: #555;">Base Imponible Neta:</td>
            <td style="text-align: right; width: 85px; font-weight: bold;">%BASE% €</td>
          </tr>
          <tr>
            <td style="text-align: right; color: #555;">Total Impuestos (IVA):</td>
            <td style="text-align: right; font-weight: bold;">%IVA% €</td>
          </tr>
        </table>
        
        <!-- CUADRO DE TOTAL: MARCO SOBRE FONDO SALVIA SUAVE (MODELO 3) -->
        <table style="width: 100%; border: 2.5px solid #344e41; border-collapse: collapse;" cellpadding="0" cellspacing="0">
          <tr>
            <td bgcolor="#eef4ed" style="background-color: #eef4ed; padding: 10px 14px; text-align: right;">
              <div style="font-size: 8.5pt; font-weight: bold; text-transform: uppercase; letter-spacing: 0.8px; color: #588157;">
                TOTAL FACTURA
              </div>
              <div style="font-size: 18pt; font-weight: bold; color: #344e41; margin-top: 2px;">
                %TOTAL% €
              </div>
            </td>
          </tr>
        </table>
      </td>
    </tr>
  </table>

  <!-- PIE CON QR Y RGPD -->
  %BLOQUE_PIE_Y_QR%

</body>
</html>
)";

    // 1. Cargar la configuración de VeriFactu para obtener el NIF y Razón Social del emisor
    VeriFactuConfig vfConfig = verifactuClass::cargarConfiguracion();

    // 2. Obtener los datos de la tienda emisora desde la base de datos local
    datosTienda = base.datosTiendaLocal(conf->getConexionLocal());
    QString nombreTienda = datosTienda.size() > 1 ? datosTienda.at(1).trimmed() : "";
    QString direccionTienda = datosTienda.size() > 2 ? datosTienda.at(2).trimmed() : "";
    QString ciudadTienda = datosTienda.size() > 3 ? datosTienda.at(3).trimmed() : "";
    QString telefonoTienda = datosTienda.size() > 4 ? datosTienda.at(4).trimmed() : "";
    QString whatsappTienda = datosTienda.size() > 5 ? datosTienda.at(5).trimmed() : "";
    QString emailTienda = datosTienda.size() > 6 ? datosTienda.at(6).trimmed() : "";

    // Formatear el nombre comercial de la tienda para la cabecera
    if (nombreTienda.isEmpty()) {
        nombreTienda = base.nombreConexionLocal();
        if (nombreTienda.isEmpty() || nombreTienda == "DB") {
            nombreTienda = "Herbolario";
        }
    }
    QString nombreTiendaDisplay = nombreTienda.toUpper();
    if (!nombreTiendaDisplay.contains("HERBOLARIO") && !nombreTiendaDisplay.contains("EMEICJAC")) {
        nombreTiendaDisplay = "HERBOLARIO " + nombreTiendaDisplay;
    }

    // Componer línea de contactos con Teléfono, WhatsApp y Email
    QString contactoTienda = "";
    if (!telefonoTienda.isEmpty()) {
        contactoTienda += "Tel: <b>" + telefonoTienda + "</b>";
    }
    if (!whatsappTienda.isEmpty()) {
        if (!contactoTienda.isEmpty()) {
            contactoTienda += " &bull; ";
        }
        contactoTienda += "WhatsApp: <b>" + whatsappTienda + "</b>";
    }
    if (!emailTienda.isEmpty()) {
        if (!contactoTienda.isEmpty()) {
            contactoTienda += " &bull; ";
        }
        contactoTienda += emailTienda;
    }

    // 3. Resolver la ruta del logotipo configurado en Directorios ("Logo factura" -> logofactura)
    QString logoFacturaConfig = base.devolverDirectorio("logofactura");
    QString logoSrc = "";
    if (!logoFacturaConfig.isEmpty() && QFile::exists(logoFacturaConfig)) {
        logoSrc = logoFacturaConfig;
    } else {
        // Fallbacks: logo general de directorios, archivo en carpeta imagenes o recurso incrustado
        QString logoGeneral = base.devolverDirectorio("logo");
        if (!logoGeneral.isEmpty() && QFile::exists(logoGeneral)) {
            logoSrc = logoGeneral;
        } else if (QFile::exists(base.devolverDirectorio("imagenes") + "/Solo_Logo.png")) {
            logoSrc = base.devolverDirectorio("imagenes") + "/Solo_Logo.png";
        } else if (QFile::exists(QCoreApplication::applicationDirPath() + "/Solo_Logo.png")) {
            logoSrc = QCoreApplication::applicationDirPath() + "/Solo_Logo.png";
        } else {
            logoSrc = ":/imagenes/Solo_Logo.png";
        }
    }

    // Formatear la fecha en formato reglamentario "yyyy-MM-dd"
    QDate fechaDate = QDate::fromString(fecha, "yyyy-MM-dd");
    if (!fechaDate.isValid()) {
        fechaDate = QDate::fromString(fecha, Qt::ISODate);
    }
    QString fechaFormateada = fechaDate.isValid() ? fechaDate.toString("yyyy-MM-dd") : fecha;

    // Razón social y NIF del emisor
    QString emisorNombre = vfConfig.emisorNombre.isEmpty() ? "Ladislao Pascual Bonilla" : vfConfig.emisorNombre;
    QString emisorNif = vfConfig.emisorNif.isEmpty() ? "20196639V" : vfConfig.emisorNif;

    // Reemplazar cabecera y datos del documento
    html.replace("%NOMBRE_TIENDA%", nombreTiendaDisplay);
    html.replace("%DIRECCION_TIENDA%", direccionTienda);
    html.replace("%CIUDAD_TIENDA%", ciudadTienda);
    html.replace("%CONTACTO_TIENDA%", contactoTienda);
    html.replace("%NUM_FACTURA%", ticket);
    html.replace("%FECHA%", fechaFormateada);
    html.replace("%HORA%", hora);
    html.replace("%FORMA_PAGO%", fPago.isEmpty() ? "Efectivo" : fPago);
    html.replace("%EMISOR_NOMBRE%", emisorNombre);
    html.replace("%EMISOR_NIF%", emisorNif);
    html.replace("%LOGO_SRC%", logoSrc);
    html.replace("%CLIENTE%", cliente);

    // 4. Procesar líneas de la factura y acumular bases imponibles e IVAs por tipo impositivo
    double totalBase = 0;
    double totalIva = 0;
    QString lineasHTML;
    QMap<int, QPair<double, double>> desgloseIva; // Clave: porcentaje de IVA, Valor: (Base, Cuota)

    consulta.first();
    consulta.previous();
    while (consulta.next()) {
        QString cantidad = consulta.value(4).toString();
        QString descripcion = consulta.value(3).toString();
        double precioVal = consulta.value(6).toDouble();
        double dtoVal = consulta.value(7).toDouble();
        double tipoIvaVal = consulta.value(5).toDouble();
        double totalVal = consulta.value(8).toDouble();

        int tipoIvaInt = qRound(tipoIvaVal);
        double baseTMP = totalVal / (1.0 + (tipoIvaVal / 100.0));
        double ivaTMP = totalVal - baseTMP;

        totalBase += baseTMP;
        totalIva += ivaTMP;

        // Acumular en desglose por tipo
        desgloseIva[tipoIvaInt].first += baseTMP;
        desgloseIva[tipoIvaInt].second += ivaTMP;

        QString dtoString = (dtoVal > 0.0) ? QString::number(dtoVal, 'f', 2) + " %" : "-";

        lineasHTML += QString(R"(
        <tr>
            <td style="text-align: center;">%1</td>
            <td class="col-desc">%2</td>
            <td>%3 €</td>
            <td>%4</td>
            <td>%5 %</td>
            <td>%6 €</td>
        </tr>
    )")
        .arg(cantidad,
             descripcion,
             QString::number(precioVal, 'f', 2),
             dtoString,
             QString::number(tipoIvaVal, 'f', 0),
             QString::number(totalVal, 'f', 2));
    }
    html.replace("%LINEAS%", lineasHTML);

    // 5. Construir la tabla de desglose tributario (IVA 4%, 10%, 21%...)
    QString desgloseHTML;
    for (auto it = desgloseIva.begin(); it != desgloseIva.end(); ++it) {
        int tipo = it.key();
        double baseSub = it.value().first;
        double cuotaSub = it.value().second;
        double totalSub = baseSub + cuotaSub;

        desgloseHTML += QString(R"(
        <tr>
            <td style="text-align: center;">%1 %</td>
            <td>%2 €</td>
            <td>%3 €</td>
            <td>%4 €</td>
        </tr>
    )")
        .arg(QString::number(tipo),
             QString::number(baseSub, 'f', 2),
             QString::number(cuotaSub, 'f', 2),
             QString::number(totalSub, 'f', 2));
    }
    if (desgloseHTML.isEmpty()) {
        desgloseHTML = "<tr><td colspan='4' style='text-align: center;'>Sin impuestos desglosados</td></tr>";
    }
    html.replace("%TABLA_DESGLOSE_IVA%", desgloseHTML);

    // Reemplazar totales
    html.replace("%BASE%", QString::number(totalBase, 'f', 2));
    html.replace("%IVA%", QString::number(totalIva, 'f', 2));
    html.replace("%TOTAL%", QString::number(totalBase + totalIva, 'f', 2));

    // 6. Integración del QR tributario de Veri*Factu y cláusula de Protección de Datos (RGPD)
    QString pieHtml = R"(
    <table style="width: 100%; margin-top: 14px; border-top: 1px solid #cbd5c5; padding-top: 8px; font-size: 7.5pt; color: #71806a;" cellpadding="0" cellspacing="0">
      <tr>
    )";

    // Generar QR de VeriFactu si está configurado y no es venta especial serie B
    QString qrPath = "";
    if (vfConfig.modo != 0 && !esSerieB) {
        QString fechaExpAEAT = fechaDate.isValid() ? fechaDate.toString("dd-MM-yyyy") : QDate::currentDate().toString("dd-MM-yyyy");
        QString urlCotejo = verifactuClass::generarUrlQR(vfConfig.emisorNif, ticket, fechaExpAEAT, total.toDouble(), vfConfig.entorno);
        QImage qrImage = verifactuClass::generarCodigoQR(urlCotejo);
        
        qrPath = base.devolverDirectorio("documentos") + "/verifactu_qr_tmp.png";
        if (!qrPath.isEmpty()) {
            qrImage.save(qrPath);
        }
    }

    if (!qrPath.isEmpty() && QFile::exists(qrPath)) {
        pieHtml += QString(R"(
        <td style="width: 75px; vertical-align: middle; text-align: center; padding-right: 12px;">
          <img src="%1" width="65" height="65" alt="QR VeriFactu" />
        </td>
        )").arg(qrPath);
    }

    pieHtml += QString(R"(
        <td style="vertical-align: middle; line-height: 1.35;">
          <b style="color: #344e41;">%1</b><br>
          <i>Tratamiento de datos personales:</i> La finalidad del tratamiento es la gestión contable y mercantil obligatoria. Los datos se conservarán durante los plazos legalmente establecidos.<br>
          <span style="color: #588157; font-weight: bold;">%2 &bull; Cuidando tu salud de forma natural.</span>
        </td>
      </tr>
    </table>
    )").arg(
        (vfConfig.modo == 1 ? "Factura verificable en la sede electrónica de la AEAT - VERI*FACTU" : "Factura expedida conforme a la normativa tributaria vigente"),
        nombreTiendaDisplay
    );

    html.replace("%BLOQUE_PIE_Y_QR%", pieHtml);

    // 7. Renderizado a documento PDF en tamaño A4 con márgenes de 15 mm
    documento.setHtml(html);
    QPrinter printer(QPrinter::HighResolution);
    printer.setOutputFormat(QPrinter::PdfFormat);
    printer.setOutputFileName(base.devolverDirectorio("documentos") + "/Factura.pdf");
    printer.setPageSize(QPageSize::A4);
    printer.setPageMargins(QMargins(15, 15, 15, 15), QPageLayout::Millimeter);
    documento.print(&printer);

    // 8. Abrir el documento generado
    QProcess::startDetached("xdg-open",
                            QStringList() << base.devolverDirectorio("documentos") + "/Factura.pdf");
}

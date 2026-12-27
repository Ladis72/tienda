#include "etiquetas.h"
#include "gestoretiquetascatalogo.h"
#include "ui_etiquetas.h"
#include <QDesktopServices>
#include <QFile>
#include <QMessageBox>
#include <QPainter>
#include <QPdfWriter>
#include <QPrinter>
#include <QProcess>
#include <QUrl>

Etiquetas::Etiquetas(QWidget *parent) : QDialog(parent), ui(new Ui::Etiquetas) {
  ui->setupUi(this);
  connect(ui->pushButton_2, &QPushButton::clicked, this,
          &Etiquetas::borrarLinea);
  modelo = new QStandardItemModel;
  llenarModelo();
  cargarComboEtiquetasCatalogo();
}

Etiquetas::~Etiquetas() { delete ui; }

void Etiquetas::on_pushButtonImprimir_clicked() {
  QList<QList<QString>> datos;
  datos.clear();
  for (int i = 0; i < modelo->rowCount(); ++i) {
    QList<QString> datosFila;
    QString nombre = modelo->item(i, 1)->text();
    if (nombre.length() > 25) {
      nombre.insert(nombre.indexOf(" ", 12), "\n");
    }
    datosFila << nombre << modelo->item(i, 2)->text();

    QString formato = modelo->item(i, 3)->text();
    QString formatoEtiqueta;
    if (formato == "Uds") {
      formatoEtiqueta = "Precio/ud: ";
      double pvp =
          classFormatear.redondear(modelo->item(i, 2)->text().toDouble() /
                                       modelo->item(i, 4)->text().toDouble(),
                                   3);
      formatoEtiqueta += QString::number(pvp);
    }
    if (formato == "Peso") {
      formatoEtiqueta = "Precio/Kg: ";
      double pvp = classFormatear.redondear(
          modelo->item(i, 2)->text().toDouble() * 1000 /
              modelo->item(i, 4)->text().toDouble(),
          3);
      formatoEtiqueta += QString::number(pvp);
    }
    if (formato == "Volumen") {
      formatoEtiqueta = "Precio/L: ";
      double pvp = classFormatear.redondear(
          modelo->item(i, 2)->text().toDouble() * 1000 /
              modelo->item(i, 4)->text().toDouble(),
          3);
      formatoEtiqueta += QString::number(pvp);
    }
    if (formato == "No definido") {
      formatoEtiqueta = "---/--- ";
    }
    datosFila << formatoEtiqueta;
    datos << datosFila;
  }
  generarPDF(datos);
  QProcess::startDetached(
      "xdg-open", QStringList() << base->devolverDirectorio("documentos") +
                                       "/Etiquetas.pdf");

  // abriPDF(QUrl::fromLocalFile(base->cargarDirectorios(conf->getConexionLocal()).at(2)).toString());
}

void Etiquetas::on_lineEditCod_returnPressed() {
  QString cod = ui->lineEditCod->text().trimmed();
  if (cod.isEmpty()) {
    return;
  }

  if (!base->existeDatoEnTabla(QSqlDatabase::database(conf->getConexionLocal()), "articulos", "cod", cod)) {
    // Resolver código auxiliar al código principal antes de añadir la etiqueta
    const QString codPrincipal = base->codigoDesdeAux(conf->getConexionLocal(), cod);
    if (codPrincipal.isEmpty() ||
        !base->existeDatoEnTabla(QSqlDatabase::database(conf->getConexionLocal()), "articulos", "cod", codPrincipal)) {
      return;
    }
    cod = codPrincipal;
  }

  base->insertarEtiqueta(conf->getConexionLocal(), cod);
  llenarModelo();
}

void Etiquetas::cargarComboEtiquetasCatalogo() {
  if (!ui->comboBoxEtiquetaCatalogo)
    return;
  ui->comboBoxEtiquetaCatalogo->clear();
  const QString conn = (conf && !conf->getConexionLocal().isEmpty())
                           ? conf->getConexionLocal()
                           : QStringLiteral("DB");
  QSqlDatabase db = QSqlDatabase::database(conn);
  const QList<EtiquetaCatalogo> todas =
      GestorEtiquetasCatalogo::listarEtiquetas(db);
  for (const EtiquetaCatalogo &et : todas) {
    ui->comboBoxEtiquetaCatalogo->addItem(
        QStringLiteral("%1 (%2 art.)").arg(et.nombre).arg(et.numArticulos),
        et.uuid);
  }
}

void Etiquetas::on_pushButtonCargarEtiqueta_clicked() {
  const QString etUuid = ui->comboBoxEtiquetaCatalogo->currentData().toString();
  if (etUuid.isEmpty())
    return;

  const QString conn = (conf && !conf->getConexionLocal().isEmpty())
                           ? conf->getConexionLocal()
                           : QStringLiteral("DB");
  QSqlDatabase db = QSqlDatabase::database(conn);
  const QSet<QString> cods =
      GestorEtiquetasCatalogo::listarCodigosConEtiqueta(db, etUuid);
  if (cods.isEmpty()) {
    QMessageBox::information(this, tr("Sin artículos"),
                             tr("No hay artículos asignados a esta etiqueta."));
    return;
  }

  int anadidos = 0;
  for (const QString &cod : cods) {
    if (base->insertarEtiqueta(conf->getConexionLocal(), cod)) {
      ++anadidos;
    }
  }
  llenarModelo();
  QMessageBox::information(
      this, tr("Etiquetas cargadas"),
      tr("Se añadieron %1 artículo(s) de la etiqueta a la cola de impresión.")
          .arg(anadidos));
}

void Etiquetas::llenarModelo() {
  modelo->clear();
  QSqlQuery listaEtiquetas = base->ejecutarSentencia("SELECT * FROM etiquetas",
                                                     conf->getConexionLocal());
  listaEtiquetas.first();
  for (int i = 0; i < listaEtiquetas.numRowsAffected(); ++i) {
    qDebug() << "COD: " << listaEtiquetas.record().value(0).toString();
    QSqlRecord registroProd = base->consulta_producto(
        conf->getConexionLocal(), listaEtiquetas.record().value(0).toString());
    if (registroProd.isEmpty()) {
      listaEtiquetas.next();
      continue;
    }
    double pvp = registroProd.value("pvp").toDouble();
    QStandardItem *cod =
        new QStandardItem(registroProd.value("cod").toString());
    QStandardItem *nombre =
        new QStandardItem(registroProd.value("descripcion").toString());
    QStandardItem *precio = new QStandardItem(QString::number(pvp, 'f', 2));
    QStandardItem *formato =
        new QStandardItem(registroProd.value("formato").toString());
    QStandardItem *cantidad =
        new QStandardItem(registroProd.value("cantformato").toString());
    modelo->setItem(i, 0, cod);
    modelo->setItem(i, 1, nombre);
    modelo->setItem(i, 2, precio);
    modelo->setItem(i, 3, formato);
    modelo->setItem(i, 4, cantidad);
    listaEtiquetas.next();
  }
  ui->tableView->setModel(modelo);
  ui->tableView->hideColumn(0);
  ui->tableView->resizeColumnsToContents();
  ui->lineEditCod->clear();
  ui->lineEditDesc->clear();
  ui->lineEditCod->setFocus();
}

void Etiquetas::on_lineEditDesc_returnPressed() {
  QSqlQuery consulta = base->buscarProducto(
      QSqlDatabase::database(conf->getConexionLocal()), "articulos", ui->lineEditDesc->text());
  consulta.first();
  BuscarProducto *buscarProducto =
      new BuscarProducto(this, std::move(consulta));
  buscarProducto->exec();
  ui->lineEditCod->setText(buscarProducto->resultado);
  emit on_lineEditCod_returnPressed();
}

void Etiquetas::on_tableView_clicked(const QModelIndex &index) {
  QModelIndex indice = modelo->index(index.row(), 0);

  QVariant dato = modelo->data(indice, Qt::EditRole);

  articuloSeleccionado = dato.toString();
}

void Etiquetas::borrarLinea() {
  if (articuloSeleccionado.isEmpty()) {
    QMessageBox *aviso = new QMessageBox(this);
    aviso->setWindowTitle("Aviso");
    aviso->setText("No se ha seleccionado ningún artículo para borrar");
    aviso->exec();
  } else {
    QSqlQuery delQuery(QSqlDatabase::database(conf->getConexionLocal()));
    delQuery.prepare("DELETE FROM etiquetas WHERE cod = ?");
    delQuery.bindValue(0, articuloSeleccionado);
    delQuery.exec();
    llenarModelo();
  }
}

void Etiquetas::on_pushButton_3_clicked() {
  QMessageBox *pregunta = new QMessageBox(this);
  pregunta->setWindowTitle("Borrar");
  pregunta->setText("¿Está seguro que quiere borrar todas las etiquetas?");
  pregunta->setStandardButtons(QMessageBox::Yes | QMessageBox::Cancel);
  pregunta->setDefaultButton(QMessageBox::Cancel);
  if (pregunta->exec() == QMessageBox::Yes) {
    qDebug() << "aceptado";
    base->ejecutarSentencia("TRUNCATE etiquetas", conf->getConexionLocal());
    llenarModelo();
  }
  return;
}

void Etiquetas::generarPDF(const QList<QList<QString>> datos) {
  QPrinter printer(QPrinter::PrinterResolution);
  printer.setOutputFormat(QPrinter::PdfFormat);
  printer.setOutputFileName(base->devolverDirectorio("documentos") +
                            "/Etiquetas.pdf");
  qDebug() << base->cargarDirectorios(conf->getConexionLocal());

  // printer.setPaperSize(QPrinter::A4);
  printer.setPageSize(QPageSize::A4);
  printer.setPageMargins(QMarginsF(4, 4, 4, 4));

  QPainter painter(&printer);

  // Fuentes utilizadas
  QFont fuenteProducto("Arial", 12, QFont::Bold);
  QFont fuentePrecio("Arial", 34, QFont::Bold);
  QFont fuenteValor("Arial", 9);

  // Calcular el ancho máximo necesario en base a los datos
  QFontMetrics fmProducto(fuenteProducto);
  QFontMetrics fmPrecio(fuentePrecio);
  QFontMetrics fmValor(fuenteValor);

  int maxAnchoTextoEnPuntos = 0;
  for (int i = 0; i < datos.size(); i++) {
      // Ignoramos el nombre del producto para el cálculo del ancho
      // de este modo forzamos a que sea lo más estrecha posible y el nombre haga salto de línea.
      maxAnchoTextoEnPuntos = std::max(maxAnchoTextoEnPuntos, fmPrecio.horizontalAdvance(datos[i][1]));
      maxAnchoTextoEnPuntos = std::max(maxAnchoTextoEnPuntos, fmValor.horizontalAdvance(datos[i][2]));
  }

  // 📏 Tamaño de cada etiqueta en mm
  int paddingMm = 6; // Margen interno de la etiqueta
  int anchoEtiqueta = (maxAnchoTextoEnPuntos / 2.83) + paddingMm; // Ancho dinámico en mm
  if (anchoEtiqueta < 38) anchoEtiqueta = 38; // Un ancho mínimo prudencial por si el precio es muy corto

  int altoEtiqueta = 30;  // Alto en mm
  int margenX = 3;        // Espacio horizontal entre etiquetas
  int margenY = 4;        // Espacio vertical entre filas

  // Calcular cuántas columnas caben dinámicamente en el A4 (210mm ancho)
  int columnas = (210 - margenX) / (anchoEtiqueta + margenX);
  if (columnas < 1) columnas = 1;

  // 🔄 Convertir de mm a puntos (1 mm ≈ 2.83 puntos)
  anchoEtiqueta *= 2.83;
  altoEtiqueta *= 2.83;
  margenX *= 2.83;
  margenY *= 2.83;
  // int filasPorPagina = printer.pageLayout().paintRect().height() /
  // (altoEtiqueta + margenY);
  int filasPorPagina = printer.height() / (altoEtiqueta + margenY);

  int x = margenX, y = margenY;
  int etiquetasEnPagina = 0;

  for (int i = 0; i < datos.size(); i++) {
    QRect rect(x, y, anchoEtiqueta, altoEtiqueta);
    painter.drawRect(rect);

    // 📌 Dibujar el contenido de la etiqueta
    int textY = y + 3;

    // Nombre del producto
    painter.setFont(fuenteProducto);
    painter.drawText(QRect(x + 5, textY, anchoEtiqueta - 10, 27),
                     Qt::AlignCenter | Qt::TextWordWrap, datos[i][0]);
    textY += 18;

    painter.setFont(fuentePrecio);
    painter.drawText(QRect(x + 5, textY, anchoEtiqueta - 10, 50),
                     Qt::AlignCenter, datos[i][1]);
    textY += 45;

    painter.setFont(fuenteValor);
    painter.drawText(QRect(x + 5, textY, anchoEtiqueta - 10, 12),
                     Qt::AlignCenter, datos[i][2]);

    // 📍 Moverse a la siguiente columna
    x += anchoEtiqueta + margenX;

    // 📌 Si llegamos a la 3ª etiqueta en una fila, saltamos a la siguiente
    if ((i + 1) % columnas == 0) {
      x = margenX;
      y += altoEtiqueta + margenY;
    }

    etiquetasEnPagina++;

    // 📝 Si llenamos la página, creamos una nueva
    if (etiquetasEnPagina >= (filasPorPagina * columnas)) {
      printer.newPage();
      x = margenX;
      y = margenY;
      etiquetasEnPagina = 0;
    }
  }

  painter.end();
  qDebug() << "Archivo etiquetas.pdf generado correctamente.";
}

void Etiquetas::abriPDF(const QString &ruta) {
  QDesktopServices::openUrl(ruta);
}

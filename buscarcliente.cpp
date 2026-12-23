#include "buscarcliente.h"
#include "ui_buscarcliente.h"

#include <QDebug>
#include <QDir>
#include <QHeaderView>
#include <QRegularExpression>
#include <QSignalBlocker>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlRecord>

// ─────────────────────────────────────────────────────────────────────────────
// ProxyClientes: filtrado multitérmino y multicampo
// ─────────────────────────────────────────────────────────────────────────────

void ProxyClientes::configurarColumnas(const QSqlRecord &rec) {
  m_colId = rec.indexOf("idCliente");
  m_colNombre = rec.indexOf("nombre");
  m_colApellidos = rec.indexOf("apellidos");
  m_colNif = rec.indexOf("nif");
  m_colTel1 = rec.indexOf("telefono");
  m_colTel2 = rec.indexOf("telefono2");
  m_colMail = rec.indexOf("mail");
  m_colDir = rec.indexOf("direccion");
  m_colCp = rec.indexOf("cp");
  m_colLocalidad = rec.indexOf("localidad");
  m_colProvincia = rec.indexOf("provincia");
  m_colDescuento = rec.indexOf("descuento");
  m_colNotas = rec.indexOf("notas");
  m_colWcId = rec.indexOf("wc_customer_id");
}

void ProxyClientes::establecerFiltros(const Filtros &filtros) {
  m_filtros = filtros;
  actualizar();
}

void ProxyClientes::actualizar() {
#if QT_VERSION >= QT_VERSION_CHECK(6, 9, 0)
  beginFilterChange();
  endFilterChange(Direction::Rows);
#else
  invalidateFilter();
#endif
}

QString ProxyClientes::leerColumna(int source_row, int col,
                                   const QModelIndex &source_parent) const {
  if (col < 0 || !sourceModel()) {
    return QString();
  }
  return sourceModel()->data(sourceModel()->index(source_row, col, source_parent)).toString();
}

QString ProxyClientes::normalizarTelefono(const QString &tel) {
  QString out;
  out.reserve(tel.size());
  for (const QChar &c : tel) {
    if (c.isDigit()) {
      out.append(c);
    }
  }
  return out;
}

bool ProxyClientes::filterAcceptsRow(int source_row,
                                     const QModelIndex &source_parent) const {
  if (!sourceModel()) {
    return true;
  }

  const QString id = leerColumna(source_row, m_colId, source_parent);
  const QString nombre = leerColumna(source_row, m_colNombre, source_parent);
  const QString apellidos = leerColumna(source_row, m_colApellidos, source_parent);
  const QString nif = leerColumna(source_row, m_colNif, source_parent);
  const QString tel1 = leerColumna(source_row, m_colTel1, source_parent);
  const QString tel2 = leerColumna(source_row, m_colTel2, source_parent);
  const QString mail = leerColumna(source_row, m_colMail, source_parent);
  const QString dir = leerColumna(source_row, m_colDir, source_parent);
  const QString cp = leerColumna(source_row, m_colCp, source_parent);
  const QString loc = leerColumna(source_row, m_colLocalidad, source_parent);
  const QString prov = leerColumna(source_row, m_colProvincia, source_parent);
  const QString notas = leerColumna(source_row, m_colNotas, source_parent);
  const double descuento =
      leerColumna(source_row, m_colDescuento, source_parent).toDouble();
  const int wcId = leerColumna(source_row, m_colWcId, source_parent).toInt();

  // 1. Filtros booleanos
  if (m_filtros.soloWeb && wcId <= 0) {
    return false;
  }
  if (m_filtros.soloConDescuento && descuento <= 0.0001) {
    return false;
  }

  // 2. Filtros avanzados por campo (AND entre todos los rellenos)
  if (!m_filtros.nombre.isEmpty()) {
    const QString nombreCompleto = (nombre + " " + apellidos).toLower();
    const QStringList terminos =
        m_filtros.nombre.toLower().split(QRegularExpression("\\s+"),
                                         Qt::SkipEmptyParts);
    for (const QString &t : terminos) {
      if (!nombreCompleto.contains(t)) {
        return false;
      }
    }
  }

  if (!m_filtros.telefono.isEmpty()) {
    const QString telBusq = normalizarTelefono(m_filtros.telefono);
    const QString t1 = normalizarTelefono(tel1);
    const QString t2 = normalizarTelefono(tel2);
    if (!telBusq.isEmpty()) {
      if (!t1.contains(telBusq) && !t2.contains(telBusq)) {
        return false;
      }
    } else if (!tel1.contains(m_filtros.telefono, Qt::CaseInsensitive) &&
               !tel2.contains(m_filtros.telefono, Qt::CaseInsensitive)) {
      return false;
    }
  }

  if (!m_filtros.nif.isEmpty() &&
      !nif.contains(m_filtros.nif, Qt::CaseInsensitive)) {
    return false;
  }

  if (!m_filtros.email.isEmpty() &&
      !mail.contains(m_filtros.email, Qt::CaseInsensitive)) {
    return false;
  }

  if (!m_filtros.localidad.isEmpty()) {
    const QString ubicacion =
        (loc + " " + dir + " " + cp + " " + prov).toLower();
    if (!ubicacion.contains(m_filtros.localidad.toLower())) {
      return false;
    }
  }

  // 3. Búsqueda rápida multitérmino sobre todos los campos principales
  if (!m_filtros.textoGlobal.isEmpty()) {
    const QString bolsa =
        QString("%1 %2 %3 %4 %5 %6 %7 %8 %9 %10 %11 %12 %13")
            .arg(id, nombre, apellidos, nif, tel1, tel2, mail, dir, cp, loc,
                 prov, notas,
                 normalizarTelefono(tel1) + " " + normalizarTelefono(tel2))
            .toLower();
    const QStringList terminos =
        m_filtros.textoGlobal.toLower().split(QRegularExpression("\\s+"),
                                              Qt::SkipEmptyParts);
    for (const QString &t : terminos) {
      if (!bolsa.contains(t)) {
        return false;
      }
    }
  }

  return true;
}

// ─────────────────────────────────────────────────────────────────────────────
// BuscarCliente
// ─────────────────────────────────────────────────────────────────────────────

BuscarCliente::BuscarCliente(QWidget *parent, QSqlQuery query)
    : QDialog(parent), ui(new Ui::BuscarCliente) {
  ui->setupUi(this);
  this->query = std::move(query);
  modelo.setQuery(std::move(this->query));

  proxyModel.setSourceModel(&modelo);
  proxyModel.setFilterCaseSensitivity(Qt::CaseInsensitive);
  proxyModel.configurarColumnas(modelo.record());

  ui->tableView->setModel(&proxyModel);
  ui->tableView->verticalHeader()->setVisible(false);

  const QSqlRecord rec = modelo.record();
  const int idCol = rec.indexOf("idCliente");
  const int nomCol = rec.indexOf("nombre");
  const int apeCol = rec.indexOf("apellidos");
  const int nifCol = rec.indexOf("nif");
  const int tlfCol = rec.indexOf("telefono");
  const int mailCol = rec.indexOf("mail");
  const int locCol = rec.indexOf("localidad");
  const int wcCol = rec.indexOf("wc_customer_id");

  if (idCol != -1) modelo.setHeaderData(idCol, Qt::Horizontal, tr("ID"));
  if (nomCol != -1) modelo.setHeaderData(nomCol, Qt::Horizontal, tr("Nombre"));
  if (apeCol != -1) modelo.setHeaderData(apeCol, Qt::Horizontal, tr("Apellidos"));
  if (nifCol != -1) modelo.setHeaderData(nifCol, Qt::Horizontal, tr("NIF"));
  if (tlfCol != -1) modelo.setHeaderData(tlfCol, Qt::Horizontal, tr("Teléfono"));
  if (mailCol != -1) modelo.setHeaderData(mailCol, Qt::Horizontal, tr("Email"));
  if (locCol != -1) modelo.setHeaderData(locCol, Qt::Horizontal, tr("Localidad"));
  if (wcCol != -1) modelo.setHeaderData(wcCol, Qt::Horizontal, tr("Web ID"));

  // Mostrar solo las columnas útiles para identificar al cliente rápidamente
  for (int i = 0; i < modelo.columnCount(); ++i) {
    const bool visible = (i == idCol || i == nomCol || i == apeCol ||
                          i == nifCol || i == tlfCol || i == mailCol ||
                          i == locCol || i == wcCol);
    ui->tableView->setColumnHidden(i, !visible);
  }

  if (idCol != -1) ui->tableView->setColumnWidth(idCol, 60);
  if (nomCol != -1) ui->tableView->setColumnWidth(nomCol, 140);
  if (apeCol != -1) ui->tableView->setColumnWidth(apeCol, 170);
  if (nifCol != -1) ui->tableView->setColumnWidth(nifCol, 95);
  if (tlfCol != -1) ui->tableView->setColumnWidth(tlfCol, 100);
  if (mailCol != -1) ui->tableView->setColumnWidth(mailCol, 180);
  if (locCol != -1) ui->tableView->setColumnWidth(locCol, 120);
  if (wcCol != -1) ui->tableView->setColumnWidth(wcCol, 65);

  ui->frame_detalles->setStyleSheet(
      "QFrame#frame_detalles { border-left: 1px solid #ddd; background-color: #fff; }");

  // Conectar cambio de selección para actualizar la ficha lateral
  connect(ui->tableView->selectionModel(), &QItemSelectionModel::currentRowChanged,
          this, &BuscarCliente::selectionChanged);

  // Conectar todos los filtros avanzados para filtrado en vivo
  connect(ui->lineEdit_filtro_nombre, &QLineEdit::textChanged, this,
          &BuscarCliente::filtrar);
  connect(ui->lineEdit_filtro_telefono, &QLineEdit::textChanged, this,
          &BuscarCliente::filtrar);
  connect(ui->lineEdit_filtro_nif, &QLineEdit::textChanged, this,
          &BuscarCliente::filtrar);
  connect(ui->lineEdit_filtro_email, &QLineEdit::textChanged, this,
          &BuscarCliente::filtrar);
  connect(ui->lineEdit_filtro_localidad, &QLineEdit::textChanged, this,
          &BuscarCliente::filtrar);
  connect(ui->checkBox_solo_web, &QCheckBox::toggled, this,
          &BuscarCliente::filtrar);
  connect(ui->checkBox_con_descuento, &QCheckBox::toggled, this,
          &BuscarCliente::filtrar);

  filtrar();
  ui->lineEdit_buscar->setFocus();
}

BuscarCliente::~BuscarCliente() { delete ui; }

void BuscarCliente::establecerFiltroInicial(const QString &texto) {
  ui->lineEdit_buscar->setText(texto.trimmed());
  if (proxyModel.rowCount() > 0) {
    ui->tableView->selectRow(0);
    mostrarDetalles(proxyModel.index(0, 0));
  }
}

void BuscarCliente::selectionChanged(const QModelIndex &current,
                                     const QModelIndex &previous) {
  Q_UNUSED(previous);
  mostrarDetalles(current);
}

void BuscarCliente::on_tableView_activated(const QModelIndex &index) {
  if (!index.isValid()) {
    return;
  }
  const QModelIndex sourceIndex = proxyModel.mapToSource(index);
  int idCol = modelo.record().indexOf("idCliente");
  if (idCol == -1) idCol = 0;
  resultado = modelo.data(modelo.index(sourceIndex.row(), idCol), Qt::EditRole).toString();
  this->accept();
}

void BuscarCliente::on_lineEdit_buscar_textChanged(const QString &) {
  filtrar();
}

void BuscarCliente::on_pushButtonLimpiarFiltros_clicked() {
  const QSignalBlocker b1(ui->lineEdit_buscar);
  const QSignalBlocker b2(ui->lineEdit_filtro_nombre);
  const QSignalBlocker b3(ui->lineEdit_filtro_telefono);
  const QSignalBlocker b4(ui->lineEdit_filtro_nif);
  const QSignalBlocker b5(ui->lineEdit_filtro_email);
  const QSignalBlocker b6(ui->lineEdit_filtro_localidad);
  const QSignalBlocker b7(ui->checkBox_solo_web);
  const QSignalBlocker b8(ui->checkBox_con_descuento);

  ui->lineEdit_buscar->clear();
  ui->lineEdit_filtro_nombre->clear();
  ui->lineEdit_filtro_telefono->clear();
  ui->lineEdit_filtro_nif->clear();
  ui->lineEdit_filtro_email->clear();
  ui->lineEdit_filtro_localidad->clear();
  ui->checkBox_solo_web->setChecked(false);
  ui->checkBox_con_descuento->setChecked(false);

  filtrar();
  ui->lineEdit_buscar->setFocus();
}

void BuscarCliente::filtrar() {
  ProxyClientes::Filtros f;
  f.textoGlobal = ui->lineEdit_buscar->text().trimmed();
  f.nombre = ui->lineEdit_filtro_nombre->text().trimmed();
  f.telefono = ui->lineEdit_filtro_telefono->text().trimmed();
  f.nif = ui->lineEdit_filtro_nif->text().trimmed();
  f.email = ui->lineEdit_filtro_email->text().trimmed();
  f.localidad = ui->lineEdit_filtro_localidad->text().trimmed();
  f.soloWeb = ui->checkBox_solo_web->isChecked();
  f.soloConDescuento = ui->checkBox_con_descuento->isChecked();
  proxyModel.establecerFiltros(f);

  const int totalVisibles = proxyModel.rowCount();
  ui->labelContadorResultados->setText(tr("%1 clientes").arg(totalVisibles));

  if (totalVisibles > 0) {
    if (!ui->tableView->currentIndex().isValid()) {
      ui->tableView->selectRow(0);
    }
    mostrarDetalles(ui->tableView->currentIndex());
  } else {
    resultado.clear();
    ui->label_info->setText(tr("No hay clientes que coincidan con los filtros."));
  }
}

void BuscarCliente::mostrarDetalles(const QModelIndex &index) {
  if (!index.isValid()) return;

  const QModelIndex sourceIndex = proxyModel.mapToSource(index);
  const QSqlRecord record = modelo.record(sourceIndex.row());

  const QString id = record.value("idCliente").toString();
  const QString nombre = record.value("nombre").toString();
  const QString apellidos = record.value("apellidos").toString();
  const QString direccion = record.value("direccion").toString();
  const QString cp = record.value("cp").toString();
  const QString localidad = record.value("localidad").toString();
  const QString provincia = record.value("provincia").toString();
  const QString nif = record.value("nif").toString();
  const QString tlf1 = record.value("telefono").toString();
  const QString tlf2 = record.value("telefono2").toString();
  const QString mail = record.value("mail").toString();
  const double descuento = record.value("descuento").toDouble();
  const QString notas = record.value("notas").toString();
  const int wcId = record.value("wc_customer_id").toInt();

  resultado = id;

  QString info = QString("<b>ID Cliente:</b> %1<br>").arg(id);
  if (wcId > 0) {
    info += QString("<b>Web (WC ID):</b> #%1<br>").arg(wcId);
  }
  info += QString("<br><b>Nombre:</b> %1<br>"
                  "<b>Apellidos:</b> %2<br>"
                  "<b>NIF:</b> %3<br><br>"
                  "<b>Dirección:</b> %4<br>"
                  "<b>Localidad:</b> %5 (%6)<br>"
                  "<b>Provincia:</b> %7<br><br>"
                  "<b>Teléfono:</b> %8<br>"
                  "<b>Teléfono 2:</b> %9<br>"
                  "<b>Email:</b> %10<br><br>"
                  "<b>Descuento:</b> %11%<br><br>"
                  "<b>Notas:</b><br>%12")
              .arg(nombre.toHtmlEscaped(),
                   apellidos.toHtmlEscaped(),
                   nif.isEmpty() ? "---" : nif.toHtmlEscaped(),
                   direccion.isEmpty() ? "---" : direccion.toHtmlEscaped(),
                   localidad.isEmpty() ? "---" : localidad.toHtmlEscaped(),
                   cp.isEmpty() ? "---" : cp.toHtmlEscaped(),
                   provincia.isEmpty() ? "---" : provincia.toHtmlEscaped(),
                   tlf1.isEmpty() ? "---" : tlf1.toHtmlEscaped(),
                   tlf2.isEmpty() ? "---" : tlf2.toHtmlEscaped(),
                   mail.isEmpty() ? "---" : mail.toHtmlEscaped(),
                   QString::number(descuento, 'f', 2),
                   notas.isEmpty() ? "---" : notas);

  ui->label_info->setText(info);
}

void BuscarCliente::reject() {
  resultado.clear();
  QDialog::reject();
}

void BuscarCliente::on_pushButtonCancelar_clicked() { this->reject(); }

void BuscarCliente::on_pushButtonAceptar_clicked() {
  QModelIndex idx = ui->tableView->currentIndex();
  if (!idx.isValid() && proxyModel.rowCount() > 0) {
    idx = proxyModel.index(0, 0);
  }
  if (!idx.isValid()) {
    return;
  }
  on_tableView_activated(idx);
}

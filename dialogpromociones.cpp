#include "dialogpromociones.h"
#include "buscarproducto.h"
#include "gestoretiquetascatalogo.h"
#include "ui_dialogpromociones.h"

#include <QColor>
#include <QDate>
#include <QHeaderView>
#include <QInputDialog>
#include <QListWidgetItem>
#include <QMessageBox>
#include <QSignalBlocker>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QTableWidgetItem>
#include <QUuid>

namespace {

/// Devuelve los códigos internos y etiquetas visibles de todos los tipos de promoción.
QList<QPair<QString, QString>> catalogoTipos() {
  return {
      {"DESCUENTO_PORCENTAJE", "Descuento (%)"},
      {"DESCUENTO_IMPORTE", "Descuento importe (€)"},
      {"PRECIO_FIJO", "Precio fijo promocional (€)"},
      {"NXM", "Lleva N y paga M (2x1, 3x2...)"},
      {"SEGUNDA_UNIDAD", "2ª unidad (o Nº) con % dto"},
      {"REGALO", "Con regalo de producto/s"},
      {"COMBO", "Combo / Pack promocional"},
      {"ESCALADO_CANTIDAD", "Escalado por cantidad"},
  };
}

} // namespace

/**
 * @brief Constructor del diálogo de gestión de promociones.
 */
DialogPromociones::DialogPromociones(QWidget *parent)
    : QDialog(parent), ui(new Ui::DialogPromociones) {
  ui->setupUi(this);

  configurarCombos();
  configurarTablas();
  cargarTiendas();

  // Proporción cómoda del splitter: lista a la izquierda, editor a la derecha
  ui->splitterPrincipal->setSizes({520, 680});

  // Conectar controles de parámetros para actualizar el resumen en tiempo real
  connect(ui->doubleSpinBoxCantidadMin,
          QOverload<double>::of(&QDoubleSpinBox::valueChanged), this,
          &DialogPromociones::actualizarResumenUI);
  connect(ui->spinBoxLleva, QOverload<int>::of(&QSpinBox::valueChanged), this,
          &DialogPromociones::actualizarResumenUI);
  connect(ui->spinBoxPaga, QOverload<int>::of(&QSpinBox::valueChanged), this,
          &DialogPromociones::actualizarResumenUI);
  connect(ui->spinBoxUnidadDto, QOverload<int>::of(&QSpinBox::valueChanged),
          this, &DialogPromociones::actualizarResumenUI);
  connect(ui->doubleSpinBoxDescuentoPct,
          QOverload<double>::of(&QDoubleSpinBox::valueChanged), this,
          &DialogPromociones::actualizarResumenUI);
  connect(ui->doubleSpinBoxDescuentoImp,
          QOverload<double>::of(&QDoubleSpinBox::valueChanged), this,
          &DialogPromociones::actualizarResumenUI);
  connect(ui->doubleSpinBoxPrecioFijo,
          QOverload<double>::of(&QDoubleSpinBox::valueChanged), this,
          &DialogPromociones::actualizarResumenUI);
  connect(ui->spinBoxLimiteUnidades,
          QOverload<int>::of(&QSpinBox::valueChanged), this,
          [this](int) {
            actualizarEtiquetaUnidadesUsadas();
            actualizarResumenUI();
          });

  limpiarEditor();
  cargarListaPromociones();
}

DialogPromociones::~DialogPromociones() { delete ui; }

/**
 * @brief Devuelve la etiqueta legible en español de un tipo de promoción.
 */
QString DialogPromociones::nombreLegibleTipo(const QString &tipo) {
  for (const auto &par : catalogoTipos()) {
    if (par.first == tipo) {
      return par.second;
    }
  }
  return tipo;
}

/**
 * @brief Genera un texto resumen claro para mostrar la regla en UI y tablas.
 */
QString DialogPromociones::resumenRegla(const QString &tipo, double cantidadMin,
                                        int lleva, int paga, int unidadDto,
                                        double descuentoPct,
                                        double descuentoImp, double precioFijo,
                                        int numRegalos) {
  const QString cantTxt = QString::number(cantidadMin, 'g', 6);
  if (tipo == "DESCUENTO_PORCENTAJE") {
    return cantidadMin > 1.0
               ? QString("-%1 % comprando desde %2 uds.")
                     .arg(QString::number(descuentoPct, 'f', 2), cantTxt)
               : QString("-%1 % sobre PVP.")
                     .arg(QString::number(descuentoPct, 'f', 2));
  }
  if (tipo == "DESCUENTO_IMPORTE") {
    return cantidadMin > 1.0
               ? QString("-%1 € comprando desde %2 uds.")
                     .arg(QString::number(descuentoImp, 'f', 2), cantTxt)
               : QString("-%1 € sobre PVP.")
                     .arg(QString::number(descuentoImp, 'f', 2));
  }
  if (tipo == "PRECIO_FIJO") {
    return QString("Precio fijo promocional: %1 €.")
        .arg(QString::number(precioFijo, 'f', 2));
  }
  if (tipo == "NXM") {
    return QString("Lleva %1 y paga %2 (%1x%2).").arg(lleva).arg(paga);
  }
  if (tipo == "SEGUNDA_UNIDAD") {
    return QString("%1ª unidad con -%2 % de descuento.")
        .arg(unidadDto)
        .arg(QString::number(descuentoPct, 'f', 2));
  }
  if (tipo == "REGALO") {
    return numRegalos > 0
               ? QString("Regala %1 producto(s) al comprar la condición.")
                     .arg(numRegalos)
               : QString("Regalo de uno o varios productos al comprar.");
  }
  if (tipo == "COMBO") {
    if (precioFijo > 0.0) {
      return QString("Combo promocional por %1 €.")
          .arg(QString::number(precioFijo, 'f', 2));
    }
    if (descuentoPct > 0.0) {
      return QString("Combo promocional con -%1 %.")
          .arg(QString::number(descuentoPct, 'f', 2));
    }
    if (descuentoImp > 0.0) {
      return QString("Combo promocional con -%1 €.")
          .arg(QString::number(descuentoImp, 'f', 2));
    }
    return QString("Combo promocional (configura precio fijo o descuento).");
  }
  if (tipo == "ESCALADO_CANTIDAD") {
    if (precioFijo > 0.0) {
      return QString("Desde %1 uds. a %2 €/ud.")
          .arg(cantTxt, QString::number(precioFijo, 'f', 2));
    }
    return QString("Desde %1 uds.: -%2 %.")
        .arg(cantTxt, QString::number(descuentoPct, 'f', 2));
  }
  return nombreLegibleTipo(tipo);
}

/**
 * @brief Calcula el estado textual de una promoción comparando fechas con hoy ("yyyy-MM-dd").
 */
QString DialogPromociones::estadoPromocion(bool activa,
                                           const QString &fechaInicio,
                                           const QString &fechaFin,
                                           int limiteUnidades,
                                           int unidadesUsadas) {
  if (limiteUnidades > 0 && unidadesUsadas >= limiteUnidades) {
    return "Agotada";
  }
  if (!activa) {
    return "Inactiva";
  }
  const QString hoy = QDate::currentDate().toString("yyyy-MM-dd");
  if (!fechaInicio.isEmpty() && hoy < fechaInicio) {
    return "Programada";
  }
  if (!fechaFin.isEmpty() && hoy > fechaFin) {
    return "Caducada";
  }
  return "Vigente";
}

/**
 * @brief Devuelve el texto legible de las tiendas en las que aplica la promoción.
 */
QString DialogPromociones::textoTiendasPromocion(const QString &promoUuid,
                                                 bool todasTiendas,
                                                 const QString &conexion) {
  if (todasTiendas) {
    return "Todas";
  }
  QSqlDatabase db = QSqlDatabase::database(conexion);
  if (!db.isOpen()) {
    return "Desconocido";
  }
  QSqlQuery q(db);
  q.prepare("SELECT COALESCE(t.nombre, CONCAT('Tienda #', pt.id_tienda)) "
            "FROM promocion_tiendas pt "
            "LEFT JOIN tiendas t ON t.id = pt.id_tienda "
            "WHERE pt.promo_uuid = ? AND pt.disponible = 1 "
            "ORDER BY pt.id_tienda");
  q.addBindValue(promoUuid);
  if (!q.exec()) {
    return "Error";
  }
  QStringList nombres;
  while (q.next()) {
    nombres.append(q.value(0).toString());
  }
  if (nombres.isEmpty()) {
    return "Ninguna";
  }
  if (nombres.size() <= 2) {
    return nombres.join(", ");
  }
  return QString("%1 tiendas").arg(nombres.size());
}

void DialogPromociones::configurarCombos() {
  QSignalBlocker b1(ui->comboBoxFiltroTipo);
  QSignalBlocker b2(ui->comboBoxFiltroEstado);
  QSignalBlocker b3(ui->comboBoxTipo);

  ui->comboBoxFiltroTipo->clear();
  ui->comboBoxFiltroTipo->addItem("Todos los tipos", "");
  ui->comboBoxTipo->clear();

  for (const auto &par : catalogoTipos()) {
    ui->comboBoxFiltroTipo->addItem(par.second, par.first);
    ui->comboBoxTipo->addItem(par.second, par.first);
  }

  ui->comboBoxFiltroEstado->clear();
  ui->comboBoxFiltroEstado->addItem("Todas", "TODAS");
  ui->comboBoxFiltroEstado->addItem("Vigentes hoy", "VIGENTE");
  ui->comboBoxFiltroEstado->addItem("Activas", "ACTIVA");
  ui->comboBoxFiltroEstado->addItem("Programadas", "PROGRAMADA");
  ui->comboBoxFiltroEstado->addItem("Caducadas", "CADUCADA");
  ui->comboBoxFiltroEstado->addItem("Inactivas", "INACTIVA");
}

void DialogPromociones::configurarTablas() {
  ui->tableWidgetPromociones->horizontalHeader()->setSectionResizeMode(
      0, QHeaderView::Stretch);
  ui->tableWidgetPromociones->horizontalHeader()->setSectionResizeMode(
      1, QHeaderView::ResizeToContents);
  ui->tableWidgetPromociones->horizontalHeader()->setSectionResizeMode(
      2, QHeaderView::ResizeToContents);
  ui->tableWidgetPromociones->horizontalHeader()->setSectionResizeMode(
      3, QHeaderView::ResizeToContents);
  ui->tableWidgetPromociones->horizontalHeader()->setSectionResizeMode(
      4, QHeaderView::ResizeToContents);
  ui->tableWidgetPromociones->verticalHeader()->setVisible(false);

  ui->tableWidgetDisparadores->horizontalHeader()->setSectionResizeMode(
      0, QHeaderView::ResizeToContents);
  ui->tableWidgetDisparadores->horizontalHeader()->setSectionResizeMode(
      1, QHeaderView::Stretch);
  ui->tableWidgetDisparadores->horizontalHeader()->setSectionResizeMode(
      2, QHeaderView::ResizeToContents);
  ui->tableWidgetDisparadores->horizontalHeader()->setSectionResizeMode(
      3, QHeaderView::ResizeToContents);
  ui->tableWidgetDisparadores->verticalHeader()->setVisible(false);

  ui->tableWidgetRegalos->horizontalHeader()->setSectionResizeMode(
      0, QHeaderView::ResizeToContents);
  ui->tableWidgetRegalos->horizontalHeader()->setSectionResizeMode(
      1, QHeaderView::Stretch);
  ui->tableWidgetRegalos->horizontalHeader()->setSectionResizeMode(
      2, QHeaderView::ResizeToContents);
  ui->tableWidgetRegalos->horizontalHeader()->setSectionResizeMode(
      3, QHeaderView::ResizeToContents);
  ui->tableWidgetRegalos->horizontalHeader()->setSectionResizeMode(
      4, QHeaderView::ResizeToContents);
  ui->tableWidgetRegalos->verticalHeader()->setVisible(false);
}

/**
 * @brief Carga el catálogo de tiendas tanto en el filtro como en la lista de asignación.
 */
void DialogPromociones::cargarTiendas() {
  QSignalBlocker bFiltro(ui->comboBoxFiltroTienda);
  ui->comboBoxFiltroTienda->clear();
  ui->comboBoxFiltroTienda->addItem("Todas las tiendas", 0);

  ui->listWidgetTiendas->clear();
  m_nombresTiendas.clear();

  QSqlDatabase db = QSqlDatabase::database(conf->getConexionLocal());
  if (!db.isOpen()) {
    return;
  }

  QSqlQuery q(db);
  if (!q.exec("SELECT id, nombre, ciudad FROM tiendas ORDER BY id")) {
    return;
  }
  while (q.next()) {
    const int id = q.value(0).toInt();
    const QString nombre = q.value(1).toString().trimmed();
    const QString ciudad = q.value(2).toString().trimmed();
    const QString etiqueta =
        ciudad.isEmpty() ? QString("%1 (ID %2)").arg(nombre).arg(id)
                         : QString("%1 - %2 (ID %3)").arg(nombre, ciudad).arg(id);

    m_nombresTiendas.insert(id, nombre.isEmpty() ? QString("Tienda #%1").arg(id) : nombre);
    ui->comboBoxFiltroTienda->addItem(nombre.isEmpty() ? etiqueta : nombre, id);

    auto *item = new QListWidgetItem(etiqueta, ui->listWidgetTiendas);
    item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
    item->setCheckState(Qt::Checked);
    item->setData(Qt::UserRole, id);
  }
}

/**
 * @brief Rellena la tabla izquierda de promociones aplicando los filtros activos.
 */
void DialogPromociones::cargarListaPromociones(const QString &uuidSeleccionar) {
  QSqlDatabase db = QSqlDatabase::database(conf->getConexionLocal());
  if (!db.isOpen()) {
    return;
  }

  const QString textoBuscar = ui->lineEditBuscar->text().trimmed();
  const QString filtroTipo = ui->comboBoxFiltroTipo->currentData().toString();
  const QString filtroEstado =
      ui->comboBoxFiltroEstado->currentData().toString();
  const int filtroTienda = ui->comboBoxFiltroTienda->currentData().toInt();

  QString sql = "SELECT p.uuid, p.nombre, p.tipo, p.activa, "
                "DATE_FORMAT(p.fecha_inicio, '%Y-%m-%d') AS f_ini, "
                "DATE_FORMAT(p.fecha_fin, '%Y-%m-%d') AS f_fin, "
                "p.todas_tiendas, p.limite_unidades, p.unidades_usadas "
                "FROM promociones p "
                "WHERE 1=1 ";

  if (!filtroTipo.isEmpty()) {
    sql += "AND p.tipo = ? ";
  }
  if (!textoBuscar.isEmpty()) {
    sql += "AND (p.nombre LIKE ? OR EXISTS ("
           "  SELECT 1 FROM promocion_articulos pa "
           "  LEFT JOIN articulos a ON a.cod = pa.cod_articulo "
           "  WHERE pa.promo_uuid = p.uuid "
           "  AND (pa.cod_articulo LIKE ? OR a.descripcion LIKE ?)"
           ")) ";
  }
  if (filtroTienda > 0) {
    sql += "AND (p.todas_tiendas = 1 OR EXISTS ("
           "  SELECT 1 FROM promocion_tiendas pt "
           "  WHERE pt.promo_uuid = p.uuid AND pt.id_tienda = ? "
           "  AND pt.disponible = 1"
           ")) ";
  }
  sql += "ORDER BY p.activa DESC, p.prioridad ASC, p.nombre ASC";

  QSqlQuery q(db);
  q.prepare(sql);
  if (!filtroTipo.isEmpty()) {
    q.addBindValue(filtroTipo);
  }
  if (!textoBuscar.isEmpty()) {
    const QString like = "%" + textoBuscar + "%";
    q.addBindValue(like);
    q.addBindValue(like);
    q.addBindValue(like);
  }
  if (filtroTienda > 0) {
    q.addBindValue(filtroTienda);
  }

  if (!q.exec()) {
    QMessageBox::warning(
        this, tr("Error"),
        tr("No se pudieron cargar las promociones:\n%1").arg(q.lastError().text()));
    return;
  }

  const bool sortingPrev = ui->tableWidgetPromociones->isSortingEnabled();
  ui->tableWidgetPromociones->setSortingEnabled(false);
  ui->tableWidgetPromociones->clearSelection();
  ui->tableWidgetPromociones->setRowCount(0);

  int filaASeleccionar = -1;
  while (q.next()) {
    const QString uuid = q.value(0).toString();
    const QString nombre = q.value(1).toString();
    const QString tipo = q.value(2).toString();
    const bool activa = q.value(3).toBool();
    const QString fIni = q.value(4).toString();
    const QString fFin = q.value(5).toString();
    const bool todasTiendas = q.value(6).toBool();
    const int limiteUds = q.value(7).toInt();
    const int usadasUds = q.value(8).toInt();

    const QString estado =
        estadoPromocion(activa, fIni, fFin, limiteUds, usadasUds);

    if (filtroEstado == "VIGENTE" && estado != "Vigente") continue;
    if (filtroEstado == "ACTIVA" && !activa) continue;
    if (filtroEstado == "PROGRAMADA" && estado != "Programada") continue;
    if (filtroEstado == "CADUCADA" && estado != "Caducada" && estado != "Agotada") continue;
    if (filtroEstado == "INACTIVA" && estado != "Inactiva" && estado != "Agotada") continue;

    const int row = ui->tableWidgetPromociones->rowCount();
    ui->tableWidgetPromociones->insertRow(row);

    const QString vigencia =
        (fIni.isEmpty() && fFin.isEmpty())
            ? "Permanente"
            : QString("%1 → %2")
                  .arg(fIni.isEmpty() ? "..." : fIni,
                       fFin.isEmpty() ? "..." : fFin);
    const QString tiendasTxt =
        textoTiendasPromocion(uuid, todasTiendas, conf->getConexionLocal());

    auto *itemNombre = new QTableWidgetItem(nombre);
    itemNombre->setData(Qt::UserRole, uuid);
    auto *itemTipo = new QTableWidgetItem(nombreLegibleTipo(tipo));
    auto *itemVigencia = new QTableWidgetItem(vigencia);
    auto *itemTiendas = new QTableWidgetItem(tiendasTxt);
    auto *itemEstado = new QTableWidgetItem(estado);

    // Colorear estado para lectura rápida
    if (estado == "Vigente") {
      itemEstado->setForeground(QColor("#2e7d32"));
    } else if (estado == "Programada") {
      itemEstado->setForeground(QColor("#1565c0"));
    } else if (estado == "Caducada" || estado == "Agotada") {
      itemEstado->setForeground(QColor("#c62828"));
    } else {
      itemEstado->setForeground(QColor("#616161"));
    }

    ui->tableWidgetPromociones->setItem(row, 0, itemNombre);
    ui->tableWidgetPromociones->setItem(row, 1, itemTipo);
    ui->tableWidgetPromociones->setItem(row, 2, itemVigencia);
    ui->tableWidgetPromociones->setItem(row, 3, itemTiendas);
    ui->tableWidgetPromociones->setItem(row, 4, itemEstado);

    if (!uuidSeleccionar.isEmpty() && uuid == uuidSeleccionar) {
      filaASeleccionar = row;
    }
  }

  ui->tableWidgetPromociones->setSortingEnabled(sortingPrev);
  ui->labelContador->setText(
      tr("%1 promociones").arg(ui->tableWidgetPromociones->rowCount()));

  if (filaASeleccionar >= 0) {
    ui->tableWidgetPromociones->selectRow(filaASeleccionar);
  }
}

void DialogPromociones::seleccionarPromocion(const QString &promoUuid) {
  if (promoUuid.isEmpty()) {
    return;
  }
  cargarListaPromociones(promoUuid);
  cargarPromocionEnEditor(promoUuid);
}

void DialogPromociones::iniciarNuevaPromocionParaArticulo(
    const QString &codArticulo) {
  limpiarEditor();
  ui->tableWidgetPromociones->clearSelection();

  if (!codArticulo.trimmed().isEmpty()) {
    QSqlDatabase db = QSqlDatabase::database(conf->getConexionLocal());
    QSqlQuery q(db);
    q.prepare("SELECT descripcion, pvp FROM articulos WHERE cod = ?");
    q.addBindValue(codArticulo.trimmed());
    if (q.exec() && q.next()) {
      ArticuloPromo ap;
      ap.codArticulo = codArticulo.trimmed();
      ap.descripcion = q.value(0).toString();
      ap.pvp = q.value(1).toDouble();
      ap.cantidad = 1.0;
      m_disparadores.append(ap);
      refrescarTablaDisparadores();
      ui->lineEditNombre->setText(
          tr("Promoción %1").arg(ap.descripcion.left(60)));
    }
  }
  ui->lineEditNombre->setFocus();
}

void DialogPromociones::limpiarEditor() {
  m_cargando = true;
  m_errorCargaArticulos = false;
  m_promoUuidActual.clear();
  m_disparadores.clear();
  m_regalos.clear();

  ui->lineEditNombre->clear();
  ui->plainTextEditDescripcion->clear();
  ui->comboBoxTipo->setCurrentIndex(0);
  ui->doubleSpinBoxCantidadMin->setValue(1.0);
  ui->spinBoxLleva->setValue(3);
  ui->spinBoxPaga->setValue(2);
  ui->spinBoxUnidadDto->setValue(2);
  ui->doubleSpinBoxDescuentoPct->setValue(0.0);
  ui->doubleSpinBoxDescuentoImp->setValue(0.0);
  ui->doubleSpinBoxPrecioFijo->setValue(0.0);

  const QDate hoy = QDate::currentDate();
  ui->checkBoxSinFechas->setChecked(false);
  ui->dateEditInicio->setDate(hoy);
  ui->dateEditFin->setDate(hoy.addDays(30));
  ui->dateEditInicio->setEnabled(true);
  ui->dateEditFin->setEnabled(true);

  m_unidadesUsadasActual = 0;
  ui->checkBoxLimitarUnidades->setChecked(false);
  ui->spinBoxLimiteUnidades->setValue(50);
  ui->spinBoxLimiteUnidades->setEnabled(false);
  ui->pushButtonResetUsadas->setEnabled(false);

  ui->spinBoxPrioridad->setValue(10);
  ui->checkBoxActiva->setChecked(true);
  ui->checkBoxAcumulable->setChecked(false);
  ui->checkBoxSoloFidelidad->setChecked(false);
  ui->checkBoxAplicarOnline->setChecked(false);

  ui->checkBoxTodasTiendas->setChecked(true);
  marcarEstadoTiendas(true);
  ui->listWidgetTiendas->setEnabled(false);
  ui->pushButtonMarcarTodasTiendas->setEnabled(false);
  ui->pushButtonDesmarcarTodasTiendas->setEnabled(false);

  refrescarTablaDisparadores();
  refrescarTablaRegalos();
  actualizarVisibilidadParametros();
  m_cargando = false;
  actualizarEtiquetaUnidadesUsadas();
  actualizarResumenUI();
}

void DialogPromociones::cargarPromocionEnEditor(const QString &promoUuid) {
  QSqlDatabase db = QSqlDatabase::database(conf->getConexionLocal());
  if (!db.isOpen() || promoUuid.isEmpty()) {
    return;
  }

  QSqlQuery q(db);
  q.prepare("SELECT nombre, descripcion, tipo, activa, "
            "DATE_FORMAT(fecha_inicio, '%Y-%m-%d'), "
            "DATE_FORMAT(fecha_fin, '%Y-%m-%d'), "
            "todas_tiendas, acumulable, prioridad, cantidad_minima, "
            "cantidad_lleva, cantidad_paga, unidad_descuento, "
            "descuento_porcentaje, descuento_importe, precio_fijo, "
            "solo_clientes_fidelidad, aplicar_online, "
            "limite_unidades, unidades_usadas "
            "FROM promociones WHERE uuid = ?");
  q.addBindValue(promoUuid);
  if (!q.exec() || !q.next()) {
    return;
  }

  m_cargando = true;
  m_errorCargaArticulos = false;
  m_promoUuidActual = promoUuid;

  ui->lineEditNombre->setText(q.value(0).toString());
  ui->plainTextEditDescripcion->setPlainText(q.value(1).toString());
  const int idxTipo = ui->comboBoxTipo->findData(q.value(2).toString());
  ui->comboBoxTipo->setCurrentIndex(idxTipo >= 0 ? idxTipo : 0);
  ui->checkBoxActiva->setChecked(q.value(3).toBool());

  const QDate fIni = QDate::fromString(q.value(4).toString(), "yyyy-MM-dd");
  const QDate fFin = QDate::fromString(q.value(5).toString(), "yyyy-MM-dd");
  const bool sinFechas = !fIni.isValid() && !fFin.isValid();
  ui->checkBoxSinFechas->setChecked(sinFechas);
  ui->dateEditInicio->setEnabled(!sinFechas);
  ui->dateEditFin->setEnabled(!sinFechas);
  const QDate hoy = QDate::currentDate();
  ui->dateEditInicio->setDate(fIni.isValid() ? fIni : hoy);
  ui->dateEditFin->setDate(fFin.isValid() ? fFin : hoy.addDays(30));

  const bool todasTiendas = q.value(6).toBool();
  ui->checkBoxTodasTiendas->setChecked(todasTiendas);
  ui->checkBoxAcumulable->setChecked(q.value(7).toBool());
  ui->spinBoxPrioridad->setValue(q.value(8).toInt());
  ui->doubleSpinBoxCantidadMin->setValue(q.value(9).toDouble());
  ui->spinBoxLleva->setValue(q.value(10).toInt());
  ui->spinBoxPaga->setValue(q.value(11).toInt());
  ui->spinBoxUnidadDto->setValue(qMax(2, q.value(12).toInt()));
  ui->doubleSpinBoxDescuentoPct->setValue(q.value(13).toDouble());
  ui->doubleSpinBoxDescuentoImp->setValue(q.value(14).toDouble());
  ui->doubleSpinBoxPrecioFijo->setValue(q.value(15).toDouble());
  ui->checkBoxSoloFidelidad->setChecked(q.value(16).toBool());
  ui->checkBoxAplicarOnline->setChecked(q.value(17).toBool());

  const int limiteUds = q.value(18).toInt();
  m_unidadesUsadasActual = q.value(19).toInt();
  const bool tieneLimite = limiteUds > 0;
  ui->checkBoxLimitarUnidades->setChecked(tieneLimite);
  ui->spinBoxLimiteUnidades->setEnabled(tieneLimite);
  ui->spinBoxLimiteUnidades->setValue(tieneLimite ? limiteUds : 50);
  ui->pushButtonResetUsadas->setEnabled(tieneLimite && m_unidadesUsadasActual > 0);

  // Cargar artículos asociados (disparadores y regalos)
  m_disparadores.clear();
  m_regalos.clear();
  QSqlQuery qArt(db);
  qArt.prepare("SELECT pa.uuid, pa.cod_articulo, COALESCE(a.descripcion, ''), "
               "COALESCE(a.pvp, 0), pa.rol, pa.cantidad, pa.descuento_regalo "
               "FROM promocion_articulos pa "
               "LEFT JOIN articulos a ON a.cod = pa.cod_articulo "
               "WHERE pa.promo_uuid = ? "
               "ORDER BY pa.rol, pa.cod_articulo");
  qArt.addBindValue(promoUuid);
  if (qArt.exec()) {
    while (qArt.next()) {
      ArticuloPromo ap;
      ap.uuid = qArt.value(0).toString();
      ap.codArticulo = qArt.value(1).toString();
      ap.descripcion = qArt.value(2).toString();
      ap.pvp = qArt.value(3).toDouble();
      ap.cantidad = qArt.value(5).toDouble();
      ap.descuentoRegalo = qArt.value(6).toDouble();
      if (qArt.value(4).toString() == "REGALO") {
        m_regalos.append(ap);
      } else {
        m_disparadores.append(ap);
      }
    }
  } else {
    // Bloquear el guardado si falló la lectura para impedir que un listado vacío borre relaciones reales
    m_errorCargaArticulos = true;
    const QString errArt = qArt.lastError().text();
    qWarning() << "DialogPromociones: error cargando promocion_articulos para"
               << promoUuid << ":" << errArt;
    QMessageBox::warning(
        this, tr("Error cargando artículos"),
        tr("No se pudieron cargar los artículos asociados a esta promoción:\n%1\n\n"
           "El guardado queda bloqueado para evitar la pérdida de datos.")
            .arg(errArt));
  }
  refrescarTablaDisparadores();
  refrescarTablaRegalos();

  // Cargar asignación por tiendas
  QSet<int> tiendasActivas;
  QSqlQuery qT(db);
  qT.prepare("SELECT id_tienda, disponible FROM promocion_tiendas "
             "WHERE promo_uuid = ?");
  qT.addBindValue(promoUuid);
  if (qT.exec()) {
    while (qT.next()) {
      if (qT.value(1).toBool()) {
        tiendasActivas.insert(qT.value(0).toInt());
      }
    }
  }
  for (int i = 0; i < ui->listWidgetTiendas->count(); ++i) {
    auto *item = ui->listWidgetTiendas->item(i);
    const int idTienda = item->data(Qt::UserRole).toInt();
    item->setCheckState((todasTiendas || tiendasActivas.contains(idTienda))
                            ? Qt::Checked
                            : Qt::Unchecked);
  }
  ui->listWidgetTiendas->setEnabled(!todasTiendas);
  ui->pushButtonMarcarTodasTiendas->setEnabled(!todasTiendas);
  ui->pushButtonDesmarcarTodasTiendas->setEnabled(!todasTiendas);

  actualizarVisibilidadParametros();
  m_cargando = false;
  actualizarEtiquetaUnidadesUsadas();
  actualizarResumenUI();
}

/**
 * @brief Muestra u oculta los campos de regla según el tipo de promoción elegido.
 */
void DialogPromociones::actualizarVisibilidadParametros() {
  const QString tipo = ui->comboBoxTipo->currentData().toString();

  const bool verCantMin = (tipo == "DESCUENTO_PORCENTAJE" ||
                           tipo == "DESCUENTO_IMPORTE" ||
                           tipo == "ESCALADO_CANTIDAD");
  const bool verNxM = (tipo == "NXM");
  const bool verUnidadDto = (tipo == "SEGUNDA_UNIDAD");
  const bool verPct = (tipo == "DESCUENTO_PORCENTAJE" ||
                       tipo == "SEGUNDA_UNIDAD" ||
                       tipo == "COMBO" ||
                       tipo == "ESCALADO_CANTIDAD");
  const bool verImp = (tipo == "DESCUENTO_IMPORTE" || tipo == "COMBO");
  const bool verPrecioFijo = (tipo == "PRECIO_FIJO" ||
                              tipo == "COMBO" ||
                              tipo == "ESCALADO_CANTIDAD");
  const bool verRegalos = (tipo == "REGALO");

  ui->labelCantidadMin->setVisible(verCantMin);
  ui->doubleSpinBoxCantidadMin->setVisible(verCantMin);

  ui->labelLleva->setVisible(verNxM);
  ui->spinBoxLleva->setVisible(verNxM);
  ui->labelPaga->setVisible(verNxM);
  ui->spinBoxPaga->setVisible(verNxM);

  ui->labelUnidadDto->setVisible(verUnidadDto);
  ui->spinBoxUnidadDto->setVisible(verUnidadDto);

  ui->labelDescuentoPct->setVisible(verPct);
  ui->doubleSpinBoxDescuentoPct->setVisible(verPct);

  ui->labelDescuentoImp->setVisible(verImp);
  ui->doubleSpinBoxDescuentoImp->setVisible(verImp);

  ui->labelPrecioFijo->setVisible(verPrecioFijo);
  ui->doubleSpinBoxPrecioFijo->setVisible(verPrecioFijo);

  ui->groupBoxRegalos->setVisible(verRegalos);
  ui->groupBoxParametros->setVisible(!verRegalos);
}

void DialogPromociones::actualizarEtiquetaUnidadesUsadas() {
  if (!ui->checkBoxLimitarUnidades->isChecked()) {
    ui->labelUnidadesUsadas->setText(tr("Sin límite de usos/unidades"));
    ui->labelUnidadesUsadas->setStyleSheet("color: #555555;");
    return;
  }
  const int limite = ui->spinBoxLimiteUnidades->value();
  const int restan = qMax(0, limite - m_unidadesUsadasActual);
  ui->labelUnidadesUsadas->setText(
      tr("Usadas: %1 / %2 (restan %3)")
          .arg(m_unidadesUsadasActual)
          .arg(limite)
          .arg(restan));
  ui->labelUnidadesUsadas->setStyleSheet(
      restan == 0 ? "color: #c62828; font-weight: bold;"
                  : "color: #2e7d32; font-weight: bold;");
  ui->pushButtonResetUsadas->setEnabled(m_unidadesUsadasActual > 0);
}

void DialogPromociones::actualizarResumenUI() {
  if (m_cargando) {
    return;
  }
  const QString tipo = ui->comboBoxTipo->currentData().toString();
  QString texto = resumenRegla(
      tipo, ui->doubleSpinBoxCantidadMin->value(), ui->spinBoxLleva->value(),
      ui->spinBoxPaga->value(), ui->spinBoxUnidadDto->value(),
      ui->doubleSpinBoxDescuentoPct->value(),
      ui->doubleSpinBoxDescuentoImp->value(),
      ui->doubleSpinBoxPrecioFijo->value(), m_regalos.size());
  if (ui->checkBoxLimitarUnidades->isChecked()) {
    const int limite = ui->spinBoxLimiteUnidades->value();
    const int restan = qMax(0, limite - m_unidadesUsadasActual);
    texto += tr(" — Límite global: %1/%2 usos (restan %3).")
                 .arg(m_unidadesUsadasActual)
                 .arg(limite)
                 .arg(restan);
  }
  ui->labelResumenRegla->setText(texto);
}

void DialogPromociones::refrescarTablaDisparadores() {
  ui->tableWidgetDisparadores->setRowCount(0);
  for (int i = 0; i < m_disparadores.size(); ++i) {
    const auto &ap = m_disparadores[i];
    ui->tableWidgetDisparadores->insertRow(i);
    ui->tableWidgetDisparadores->setItem(
        i, 0, new QTableWidgetItem(ap.codArticulo));
    ui->tableWidgetDisparadores->setItem(
        i, 1, new QTableWidgetItem(ap.descripcion));
    ui->tableWidgetDisparadores->setItem(
        i, 2, new QTableWidgetItem(QString::number(ap.pvp, 'f', 2) + " €"));
    ui->tableWidgetDisparadores->setItem(
        i, 3, new QTableWidgetItem(QString::number(ap.cantidad, 'g', 6)));
  }
}

void DialogPromociones::refrescarTablaRegalos() {
  ui->tableWidgetRegalos->setRowCount(0);
  for (int i = 0; i < m_regalos.size(); ++i) {
    const auto &ap = m_regalos[i];
    ui->tableWidgetRegalos->insertRow(i);
    ui->tableWidgetRegalos->setItem(i, 0, new QTableWidgetItem(ap.codArticulo));
    ui->tableWidgetRegalos->setItem(i, 1, new QTableWidgetItem(ap.descripcion));
    ui->tableWidgetRegalos->setItem(
        i, 2, new QTableWidgetItem(QString::number(ap.pvp, 'f', 2) + " €"));
    ui->tableWidgetRegalos->setItem(
        i, 3, new QTableWidgetItem(QString::number(ap.cantidad, 'g', 6)));
    ui->tableWidgetRegalos->setItem(
        i, 4,
        new QTableWidgetItem(QString::number(ap.descuentoRegalo, 'f', 2) +
                             " %"));
  }
}

/**
 * @brief Abre el buscador estándar de artículos y devuelve código, descripción y PVP.
 */
bool DialogPromociones::seleccionarArticuloDialogo(QString &codOut,
                                                   QString &descOut,
                                                   double &pvpOut) {
  QSqlDatabase db = QSqlDatabase::database(conf->getConexionLocal());
  QSqlQuery consulta = base.buscarProducto(db, "articulos", "");
  BuscarProducto dlg(this, consulta);
  if (dlg.exec() != QDialog::Accepted || dlg.resultado.trimmed().isEmpty()) {
    return false;
  }

  codOut = dlg.resultado.trimmed();
  QSqlQuery q(db);
  q.prepare("SELECT descripcion, pvp FROM articulos WHERE cod = ?");
  q.addBindValue(codOut);
  if (q.exec() && q.next()) {
    descOut = q.value(0).toString();
    pvpOut = q.value(1).toDouble();
  } else {
    descOut.clear();
    pvpOut = 0.0;
  }
  return true;
}

void DialogPromociones::marcarEstadoTiendas(bool marcar) {
  for (int i = 0; i < ui->listWidgetTiendas->count(); ++i) {
    ui->listWidgetTiendas->item(i)->setCheckState(marcar ? Qt::Checked
                                                         : Qt::Unchecked);
  }
}

/**
 * @brief Valida y persiste la promoción, sus artículos y su asignación por tienda.
 */
bool DialogPromociones::guardarPromocion() {
  if (m_errorCargaArticulos) {
    QMessageBox::critical(
        this, tr("Guardado bloqueado"),
        tr("No se puede guardar esta promoción porque falló la carga de sus "
           "artículos asociados. Corrige el error de base de datos y vuelve a "
           "seleccionarla para evitar borrar los artículos."));
    return false;
  }

  const QString nombre = ui->lineEditNombre->text().trimmed();
  const QString tipo = ui->comboBoxTipo->currentData().toString();

  if (nombre.isEmpty()) {
    QMessageBox::warning(this, tr("Datos incompletos"),
                         tr("Introduce un nombre para la promoción."));
    ui->tabWidgetEditor->setCurrentIndex(0);
    ui->lineEditNombre->setFocus();
    return false;
  }

  if (!ui->checkBoxSinFechas->isChecked() &&
      ui->dateEditFin->date() < ui->dateEditInicio->date()) {
    QMessageBox::warning(
        this, tr("Fechas incorrectas"),
        tr("La fecha de fin no puede ser anterior a la fecha de inicio."));
    ui->tabWidgetEditor->setCurrentIndex(0);
    ui->dateEditFin->setFocus();
    return false;
  }

  if (tipo == "NXM" && (ui->spinBoxPaga->value() < 1 ||
                        ui->spinBoxLleva->value() <= ui->spinBoxPaga->value())) {
    QMessageBox::warning(
        this, tr("Regla NxM incorrecta"),
        tr("En una promoción NxM, el valor 'Lleva (N)' debe ser mayor que "
           "'Paga (M)' y M debe ser al menos 1."));
    ui->tabWidgetEditor->setCurrentIndex(0);
    ui->spinBoxLleva->setFocus();
    return false;
  }

  if (tipo == "REGALO") {
    if (m_disparadores.isEmpty() || m_regalos.isEmpty()) {
      QMessageBox::warning(
          this, tr("Faltan artículos"),
          tr("Una promoción con regalo requiere al menos un artículo "
             "disparador y al menos un producto de regalo."));
      ui->tabWidgetEditor->setCurrentIndex(1);
      return false;
    }
  }

  if (tipo == "COMBO") {
    double sumaUnidades = 0.0;
    for (const auto &ap : std::as_const(m_disparadores)) {
      sumaUnidades += ap.cantidad;
    }
    if (m_disparadores.isEmpty() || sumaUnidades < 2.0) {
      QMessageBox::warning(
          this, tr("Combo incompleto"),
          tr("Un combo promocional requiere al menos 2 artículos (o 1 con "
             "cantidad mínima de 2)."));
      ui->tabWidgetEditor->setCurrentIndex(1);
      return false;
    }
    if (ui->doubleSpinBoxPrecioFijo->value() <= 0.0 &&
        ui->doubleSpinBoxDescuentoPct->value() <= 0.0 &&
        ui->doubleSpinBoxDescuentoImp->value() <= 0.0) {
      QMessageBox::warning(
          this, tr("Beneficio no definido"),
          tr("Indica un precio fijo, un % de descuento o un importe de "
             "descuento para el combo."));
      ui->tabWidgetEditor->setCurrentIndex(0);
      return false;
    }
  }

  if (tipo != "REGALO" && tipo != "COMBO" && m_disparadores.isEmpty()) {
    QMessageBox::warning(
        this, tr("Faltan artículos"),
        tr("Debes añadir al menos un artículo disparador para que la promoción "
           "pueda aplicarse en el TPV."));
    ui->tabWidgetEditor->setCurrentIndex(1);
    return false;
  }

  const bool todasTiendas = ui->checkBoxTodasTiendas->isChecked();
  int numTiendasMarcadas = 0;
  for (int i = 0; i < ui->listWidgetTiendas->count(); ++i) {
    if (ui->listWidgetTiendas->item(i)->checkState() == Qt::Checked) {
      ++numTiendasMarcadas;
    }
  }
  if (!todasTiendas && numTiendasMarcadas == 0) {
    const auto resp = QMessageBox::question(
        this, tr("Sin tiendas seleccionadas"),
        tr("No has marcado ninguna tienda disponible para esta promoción.\n"
           "¿Deseas guardarla igualmente (no se aplicará en ninguna tienda)?"),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
    if (resp != QMessageBox::Yes) {
      ui->tabWidgetEditor->setCurrentIndex(2);
      return false;
    }
  }

  QSqlDatabase db = QSqlDatabase::database(conf->getConexionLocal());
  if (!db.isOpen()) {
    return false;
  }

  if (!db.transaction()) {
    QMessageBox::critical(this, tr("Error"),
                          tr("No se pudo iniciar la transacción en BD."));
    return false;
  }

  const QString promoUuid =
      m_promoUuidActual.isEmpty()
          ? QUuid::createUuid().toString(QUuid::WithoutBraces)
          : m_promoUuidActual;

  const QVariant vFechaIni =
      ui->checkBoxSinFechas->isChecked()
          ? QVariant(QMetaType(QMetaType::QString))
          : QVariant(ui->dateEditInicio->date().toString("yyyy-MM-dd"));
  const QVariant vFechaFin =
      ui->checkBoxSinFechas->isChecked()
          ? QVariant(QMetaType(QMetaType::QString))
          : QVariant(ui->dateEditFin->date().toString("yyyy-MM-dd"));

  const int limiteUds = ui->checkBoxLimitarUnidades->isChecked()
                            ? ui->spinBoxLimiteUnidades->value()
                            : 0;
  // Si el cupo ya está agotado al guardar, asegurar que quede desactivada
  const int activaGuardar =
      (ui->checkBoxActiva->isChecked() &&
       !(limiteUds > 0 && m_unidadesUsadasActual >= limiteUds))
          ? 1
          : 0;

  QSqlQuery q(db);
  q.prepare(
      "INSERT INTO promociones "
      "(uuid, nombre, descripcion, tipo, activa, fecha_inicio, fecha_fin, "
      " todas_tiendas, acumulable, prioridad, cantidad_minima, cantidad_lleva, "
      " cantidad_paga, unidad_descuento, descuento_porcentaje, "
      " descuento_importe, precio_fijo, solo_clientes_fidelidad, "
      " aplicar_online, limite_unidades, unidades_usadas, creado_por) "
      "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
      "ON DUPLICATE KEY UPDATE "
      "nombre=VALUES(nombre), descripcion=VALUES(descripcion), "
      "tipo=VALUES(tipo), activa=VALUES(activa), "
      "fecha_inicio=VALUES(fecha_inicio), fecha_fin=VALUES(fecha_fin), "
      "todas_tiendas=VALUES(todas_tiendas), acumulable=VALUES(acumulable), "
      "prioridad=VALUES(prioridad), cantidad_minima=VALUES(cantidad_minima), "
      "cantidad_lleva=VALUES(cantidad_lleva), "
      "cantidad_paga=VALUES(cantidad_paga), "
      "unidad_descuento=VALUES(unidad_descuento), "
      "descuento_porcentaje=VALUES(descuento_porcentaje), "
      "descuento_importe=VALUES(descuento_importe), "
      "precio_fijo=VALUES(precio_fijo), "
      "solo_clientes_fidelidad=VALUES(solo_clientes_fidelidad), "
      "aplicar_online=VALUES(aplicar_online), "
      "limite_unidades=VALUES(limite_unidades), "
      "unidades_usadas=VALUES(unidades_usadas)");
  q.addBindValue(promoUuid);
  q.addBindValue(nombre);
  q.addBindValue(ui->plainTextEditDescripcion->toPlainText().trimmed());
  q.addBindValue(tipo);
  q.addBindValue(activaGuardar);
  q.addBindValue(vFechaIni);
  q.addBindValue(vFechaFin);
  q.addBindValue(todasTiendas ? 1 : 0);
  q.addBindValue(ui->checkBoxAcumulable->isChecked() ? 1 : 0);
  q.addBindValue(ui->spinBoxPrioridad->value());
  q.addBindValue(ui->doubleSpinBoxCantidadMin->value());
  q.addBindValue(ui->spinBoxLleva->value());
  q.addBindValue(ui->spinBoxPaga->value());
  q.addBindValue(ui->spinBoxUnidadDto->value());
  q.addBindValue(ui->doubleSpinBoxDescuentoPct->value());
  q.addBindValue(ui->doubleSpinBoxDescuentoImp->value());
  q.addBindValue(ui->doubleSpinBoxPrecioFijo->value());
  q.addBindValue(ui->checkBoxSoloFidelidad->isChecked() ? 1 : 0);
  q.addBindValue(ui->checkBoxAplicarOnline->isChecked() ? 1 : 0);
  q.addBindValue(limiteUds);
  q.addBindValue(m_unidadesUsadasActual);
  q.addBindValue(conf->getUsuario());

  if (!q.exec()) {
    const QString err = q.lastError().text();
    db.rollback();
    QMessageBox::critical(this, tr("Error guardando promoción"), err);
    return false;
  }

  // Reconciliar promocion_articulos preservando UUID existentes
  QStringList uuidsConservados;
  auto upsertArticulo = [&](ArticuloPromo &ap, const QString &rol) -> bool {
    if (ap.uuid.isEmpty()) {
      ap.uuid = QUuid::createUuid().toString(QUuid::WithoutBraces);
    }
    QSqlQuery qA(db);
    qA.prepare("INSERT INTO promocion_articulos "
               "(uuid, promo_uuid, cod_articulo, rol, cantidad, "
               " descuento_regalo) "
               "VALUES (?, ?, ?, ?, ?, ?) "
               "ON DUPLICATE KEY UPDATE "
               "cantidad=VALUES(cantidad), "
               "descuento_regalo=VALUES(descuento_regalo)");
    qA.addBindValue(ap.uuid);
    qA.addBindValue(promoUuid);
    qA.addBindValue(ap.codArticulo);
    qA.addBindValue(rol);
    qA.addBindValue(ap.cantidad);
    qA.addBindValue(ap.descuentoRegalo);
    if (!qA.exec()) {
      return false;
    }
    // Recuperar el UUID real en caso de choque con UNIQUE KEY previa
    QSqlQuery qId(db);
    qId.prepare("SELECT uuid FROM promocion_articulos "
                "WHERE promo_uuid = ? AND cod_articulo = ? AND rol = ?");
    qId.addBindValue(promoUuid);
    qId.addBindValue(ap.codArticulo);
    qId.addBindValue(rol);
    if (qId.exec() && qId.next()) {
      ap.uuid = qId.value(0).toString();
    }
    uuidsConservados.append(ap.uuid);
    return true;
  };

  for (auto &ap : m_disparadores) {
    if (!upsertArticulo(ap, "DISPARADOR")) {
      db.rollback();
      QMessageBox::critical(this, tr("Error"),
                            tr("No se pudieron guardar los artículos disparadores."));
      return false;
    }
  }
  if (tipo == "REGALO") {
    for (auto &ap : m_regalos) {
      if (!upsertArticulo(ap, "REGALO")) {
        db.rollback();
        QMessageBox::critical(this, tr("Error"),
                              tr("No se pudieron guardar los artículos de regalo."));
        return false;
      }
    }
  }

  // Eliminar relaciones promocion_articulos que ya no están en la lista
  if (uuidsConservados.isEmpty()) {
    QSqlQuery qDel(db);
    qDel.prepare("DELETE FROM promocion_articulos WHERE promo_uuid = ?");
    qDel.addBindValue(promoUuid);
    qDel.exec();
  } else {
    QString placeholders;
    for (int i = 0; i < uuidsConservados.size(); ++i) {
      placeholders += (i == 0 ? "?" : ",?");
    }
    QSqlQuery qDel(db);
    qDel.prepare(
        QString("DELETE FROM promocion_articulos "
                "WHERE promo_uuid = ? AND uuid NOT IN (%1)")
            .arg(placeholders));
    qDel.addBindValue(promoUuid);
    for (const QString &u : std::as_const(uuidsConservados)) {
      qDel.addBindValue(u);
    }
    qDel.exec();
  }

  // Reconciliar disponibilidad por tienda en promocion_tiendas
  if (todasTiendas) {
    QSqlQuery qDelT(db);
    qDelT.prepare("DELETE FROM promocion_tiendas WHERE promo_uuid = ?");
    qDelT.addBindValue(promoUuid);
    qDelT.exec();
  } else {
    for (int i = 0; i < ui->listWidgetTiendas->count(); ++i) {
      auto *item = ui->listWidgetTiendas->item(i);
      const int idTienda = item->data(Qt::UserRole).toInt();
      const int disponible = (item->checkState() == Qt::Checked) ? 1 : 0;

      QSqlQuery qT(db);
      qT.prepare("INSERT INTO promocion_tiendas "
                 "(uuid, promo_uuid, id_tienda, disponible) "
                 "VALUES (?, ?, ?, ?) "
                 "ON DUPLICATE KEY UPDATE disponible=VALUES(disponible)");
      qT.addBindValue(QUuid::createUuid().toString(QUuid::WithoutBraces));
      qT.addBindValue(promoUuid);
      qT.addBindValue(idTienda);
      qT.addBindValue(disponible);
      if (!qT.exec()) {
        db.rollback();
        QMessageBox::critical(this, tr("Error"),
                              tr("No se pudo guardar la disponibilidad por tienda."));
        return false;
      }
    }
  }

  if (!db.commit()) {
    db.rollback();
    QMessageBox::critical(this, tr("Error"),
                          tr("No se pudo confirmar la transacción en BD."));
    return false;
  }

  m_promoUuidActual = promoUuid;
  cargarListaPromociones(promoUuid);
  QMessageBox::information(this, tr("Promoción guardada"),
                           tr("La promoción se ha guardado correctamente."));
  return true;
}

// ── Slots de filtros y selección ────────────────────────────────────────────

void DialogPromociones::on_lineEditBuscar_textChanged(const QString &) {
  cargarListaPromociones(m_promoUuidActual);
}

void DialogPromociones::on_comboBoxFiltroTipo_currentIndexChanged(int) {
  cargarListaPromociones(m_promoUuidActual);
}

void DialogPromociones::on_comboBoxFiltroEstado_currentIndexChanged(int) {
  cargarListaPromociones(m_promoUuidActual);
}

void DialogPromociones::on_comboBoxFiltroTienda_currentIndexChanged(int) {
  cargarListaPromociones(m_promoUuidActual);
}

void DialogPromociones::on_tableWidgetPromociones_itemSelectionChanged() {
  const auto filas = ui->tableWidgetPromociones->selectionModel()->selectedRows();
  if (filas.isEmpty()) {
    return;
  }
  const int row = filas.first().row();
  auto *item = ui->tableWidgetPromociones->item(row, 0);
  if (!item) {
    return;
  }
  cargarPromocionEnEditor(item->data(Qt::UserRole).toString());
}

// ── Slots de acciones principales ───────────────────────────────────────────

void DialogPromociones::on_pushButtonNueva_clicked() {
  ui->tableWidgetPromociones->clearSelection();
  limpiarEditor();
  ui->tabWidgetEditor->setCurrentIndex(0);
  ui->lineEditNombre->setFocus();
}

void DialogPromociones::on_pushButtonDuplicar_clicked() {
  if (m_promoUuidActual.isEmpty()) {
    QMessageBox::information(this, tr("Duplicar"),
                             tr("Selecciona primero una promoción para duplicar."));
    return;
  }
  // Al limpiar el UUID actual y los UUIDs de artículos, al guardar se creará una copia nueva
  m_promoUuidActual.clear();
  m_unidadesUsadasActual = 0;
  for (auto &ap : m_disparadores) ap.uuid.clear();
  for (auto &ap : m_regalos) ap.uuid.clear();
  ui->lineEditNombre->setText(ui->lineEditNombre->text() + tr(" (Copia)"));
  ui->tableWidgetPromociones->clearSelection();
  actualizarEtiquetaUnidadesUsadas();
  actualizarResumenUI();
  ui->lineEditNombre->setFocus();
}

void DialogPromociones::on_pushButtonToggleActiva_clicked() {
  if (m_promoUuidActual.isEmpty()) {
    QMessageBox::information(
        this, tr("Activar / Desactivar"),
        tr("Selecciona primero una promoción de la lista."));
    return;
  }
  const bool nuevoEstado = !ui->checkBoxActiva->isChecked();
  QSqlDatabase db = QSqlDatabase::database(conf->getConexionLocal());
  QSqlQuery q(db);
  q.prepare("UPDATE promociones SET activa = ? WHERE uuid = ?");
  q.addBindValue(nuevoEstado ? 1 : 0);
  q.addBindValue(m_promoUuidActual);
  if (!q.exec()) {
    QMessageBox::warning(this, tr("Error"),
                         tr("No se pudo actualizar el estado:\n%1")
                             .arg(q.lastError().text()));
    return;
  }
  ui->checkBoxActiva->setChecked(nuevoEstado);
  cargarListaPromociones(m_promoUuidActual);
}

void DialogPromociones::on_pushButtonEliminar_clicked() {
  if (m_promoUuidActual.isEmpty()) {
    QMessageBox::information(this, tr("Eliminar"),
                             tr("Selecciona primero una promoción para eliminar."));
    return;
  }
  const auto resp = QMessageBox::question(
      this, tr("Confirmar eliminación"),
      tr("¿Seguro que deseas eliminar la promoción «%1»?")
          .arg(ui->lineEditNombre->text()),
      QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
  if (resp != QMessageBox::Yes) {
    return;
  }

  QSqlDatabase db = QSqlDatabase::database(conf->getConexionLocal());
  if (!db.transaction()) {
    return;
  }
  QSqlQuery q1(db);
  q1.prepare("DELETE FROM promocion_articulos WHERE promo_uuid = ?");
  q1.addBindValue(m_promoUuidActual);
  QSqlQuery q2(db);
  q2.prepare("DELETE FROM promocion_tiendas WHERE promo_uuid = ?");
  q2.addBindValue(m_promoUuidActual);
  QSqlQuery q3(db);
  q3.prepare("DELETE FROM promociones WHERE uuid = ?");
  q3.addBindValue(m_promoUuidActual);

  if (!q1.exec() || !q2.exec() || !q3.exec() || !db.commit()) {
    db.rollback();
    QMessageBox::critical(this, tr("Error"),
                          tr("No se pudo eliminar la promoción."));
    return;
  }

  limpiarEditor();
  cargarListaPromociones();
}

void DialogPromociones::on_pushButtonGuardar_clicked() { guardarPromocion(); }

// ── Slots del editor ────────────────────────────────────────────────────────

void DialogPromociones::on_comboBoxTipo_currentIndexChanged(int) {
  actualizarVisibilidadParametros();
  actualizarResumenUI();
}

void DialogPromociones::on_checkBoxSinFechas_toggled(bool checked) {
  ui->dateEditInicio->setEnabled(!checked);
  ui->dateEditFin->setEnabled(!checked);
}

void DialogPromociones::on_checkBoxLimitarUnidades_toggled(bool checked) {
  ui->spinBoxLimiteUnidades->setEnabled(checked);
  ui->pushButtonResetUsadas->setEnabled(checked && m_unidadesUsadasActual > 0);
  actualizarEtiquetaUnidadesUsadas();
  actualizarResumenUI();
}

void DialogPromociones::on_pushButtonResetUsadas_clicked() {
  const auto resp = QMessageBox::question(
      this, tr("Reiniciar contador"),
      tr("¿Poner a 0 las unidades/usos consumidos de esta promoción?"),
      QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
  if (resp != QMessageBox::Yes) {
    return;
  }
  m_unidadesUsadasActual = 0;
  actualizarEtiquetaUnidadesUsadas();
  actualizarResumenUI();
}

void DialogPromociones::on_checkBoxTodasTiendas_toggled(bool checked) {
  ui->listWidgetTiendas->setEnabled(!checked);
  ui->pushButtonMarcarTodasTiendas->setEnabled(!checked);
  ui->pushButtonDesmarcarTodasTiendas->setEnabled(!checked);
  if (checked) {
    marcarEstadoTiendas(true);
  }
}

void DialogPromociones::on_pushButtonMarcarTodasTiendas_clicked() {
  marcarEstadoTiendas(true);
}

void DialogPromociones::on_pushButtonDesmarcarTodasTiendas_clicked() {
  marcarEstadoTiendas(false);
}

// ── Slots de artículos disparadores y regalos ───────────────────────────────

void DialogPromociones::on_pushButtonAnadirArticulo_clicked() {
  QString cod, desc;
  double pvp = 0.0;
  if (!seleccionarArticuloDialogo(cod, desc, pvp)) {
    return;
  }

  bool ok = false;
  const double cant = QInputDialog::getDouble(
      this, tr("Cantidad requerida"),
      tr("Cantidad para %1 (%2):").arg(desc, cod), 1.0, 0.001, 9999.0, 3, &ok);
  if (!ok) {
    return;
  }

  for (auto &ap : m_disparadores) {
    if (ap.codArticulo == cod) {
      ap.cantidad = cant;
      refrescarTablaDisparadores();
      return;
    }
  }
  ArticuloPromo ap;
  ap.codArticulo = cod;
  ap.descripcion = desc;
  ap.pvp = pvp;
  ap.cantidad = cant;
  m_disparadores.append(ap);
  refrescarTablaDisparadores();
}

void DialogPromociones::on_pushButtonAnadirPorEtiqueta_clicked() {
  const QString conn = (conf && !conf->getConexionLocal().isEmpty())
                           ? conf->getConexionLocal()
                           : QStringLiteral("DB");
  QSqlDatabase db = QSqlDatabase::database(conn);
  const QList<EtiquetaCatalogo> etiquetas =
      GestorEtiquetasCatalogo::listarEtiquetas(db);
  if (etiquetas.isEmpty()) {
    QMessageBox::information(this, tr("Sin etiquetas"),
                             tr("No hay etiquetas de catálogo creadas."));
    return;
  }

  QStringList opciones;
  opciones.reserve(etiquetas.size());
  for (const EtiquetaCatalogo &et : etiquetas) {
    opciones.append(tr("%1 (%2 · %3 art.)")
                        .arg(et.nombre, et.grupo)
                        .arg(et.numArticulos));
  }

  bool okSel = false;
  const QString elegida = QInputDialog::getItem(
      this, tr("Añadir artículos por etiqueta"),
      tr("Selecciona la etiqueta de catálogo:"), opciones, 0, false, &okSel);
  if (!okSel)
    return;

  const int idx = opciones.indexOf(elegida);
  if (idx < 0 || idx >= etiquetas.size())
    return;

  bool okCant = false;
  const double cant = QInputDialog::getDouble(
      this, tr("Cantidad requerida"),
      tr("Cantidad para todos los artículos de «%1»:")
          .arg(etiquetas.at(idx).nombre),
      1.0, 0.001, 9999.0, 3, &okCant);
  if (!okCant)
    return;

  const QSet<QString> cods = GestorEtiquetasCatalogo::listarCodigosConEtiqueta(
      db, etiquetas.at(idx).uuid);
  if (cods.isEmpty()) {
    QMessageBox::information(
        this, tr("Sin artículos"),
        tr("La etiqueta seleccionada no tiene artículos asignados."));
    return;
  }

  // Evitar duplicados en la lista de disparadores actual
  QSet<QString> yaIncluidos;
  for (const auto &ap : m_disparadores) {
    yaIncluidos.insert(ap.codArticulo);
  }

  int anadidos = 0;
  for (const QString &cod : cods) {
    if (yaIncluidos.contains(cod))
      continue;
    QSqlQuery qArt(db);
    qArt.prepare("SELECT descripcion, pvp FROM articulos WHERE cod = ? LIMIT 1");
    qArt.addBindValue(cod);
    if (qArt.exec() && qArt.next()) {
      ArticuloPromo ap;
      ap.codArticulo = cod;
      ap.descripcion = qArt.value(0).toString();
      ap.pvp = qArt.value(1).toDouble();
      ap.cantidad = cant;
      m_disparadores.append(ap);
      yaIncluidos.insert(cod);
      ++anadidos;
    }
  }

  refrescarTablaDisparadores();
  QMessageBox::information(
      this, tr("Artículos añadidos"),
      tr("Se añadieron %1 artículo(s) de la etiqueta «%2».")
          .arg(anadidos)
          .arg(etiquetas.at(idx).nombre));
}

void DialogPromociones::on_pushButtonEditarCantArticulo_clicked() {
  const int row = ui->tableWidgetDisparadores->currentRow();
  if (row < 0 || row >= m_disparadores.size()) {
    return;
  }
  bool ok = false;
  const double cant = QInputDialog::getDouble(
      this, tr("Cambiar cantidad"),
      tr("Cantidad para %1:").arg(m_disparadores[row].descripcion),
      m_disparadores[row].cantidad, 0.001, 9999.0, 3, &ok);
  if (!ok) {
    return;
  }
  m_disparadores[row].cantidad = cant;
  refrescarTablaDisparadores();
}

void DialogPromociones::on_pushButtonQuitarArticulo_clicked() {
  const int row = ui->tableWidgetDisparadores->currentRow();
  if (row < 0 || row >= m_disparadores.size()) {
    return;
  }
  m_disparadores.removeAt(row);
  refrescarTablaDisparadores();
}

void DialogPromociones::on_pushButtonAnadirRegalo_clicked() {
  QString cod, desc;
  double pvp = 0.0;
  if (!seleccionarArticuloDialogo(cod, desc, pvp)) {
    return;
  }

  bool ok = false;
  const double cant = QInputDialog::getDouble(
      this, tr("Cantidad de regalo"),
      tr("Unidades de regalo para %1 (%2):").arg(desc, cod), 1.0, 0.001, 9999.0,
      3, &ok);
  if (!ok) {
    return;
  }
  const double dto = QInputDialog::getDouble(
      this, tr("Descuento en el regalo"),
      tr("% de descuento en el producto regalo (100% = gratis):"), 100.0, 0.0,
      100.0, 2, &ok);
  if (!ok) {
    return;
  }

  for (auto &ap : m_regalos) {
    if (ap.codArticulo == cod) {
      ap.cantidad = cant;
      ap.descuentoRegalo = dto;
      refrescarTablaRegalos();
      actualizarResumenUI();
      return;
    }
  }
  ArticuloPromo ap;
  ap.codArticulo = cod;
  ap.descripcion = desc;
  ap.pvp = pvp;
  ap.cantidad = cant;
  ap.descuentoRegalo = dto;
  m_regalos.append(ap);
  refrescarTablaRegalos();
  actualizarResumenUI();
}

void DialogPromociones::on_pushButtonEditarRegalo_clicked() {
  const int row = ui->tableWidgetRegalos->currentRow();
  if (row < 0 || row >= m_regalos.size()) {
    return;
  }
  bool ok = false;
  const double cant = QInputDialog::getDouble(
      this, tr("Cantidad de regalo"),
      tr("Unidades de regalo para %1:").arg(m_regalos[row].descripcion),
      m_regalos[row].cantidad, 0.001, 9999.0, 3, &ok);
  if (!ok) {
    return;
  }
  const double dto = QInputDialog::getDouble(
      this, tr("Descuento en el regalo"),
      tr("% de descuento en el producto regalo (100% = gratis):"),
      m_regalos[row].descuentoRegalo, 0.0, 100.0, 2, &ok);
  if (!ok) {
    return;
  }
  m_regalos[row].cantidad = cant;
  m_regalos[row].descuentoRegalo = dto;
  refrescarTablaRegalos();
}

void DialogPromociones::on_pushButtonQuitarRegalo_clicked() {
  const int row = ui->tableWidgetRegalos->currentRow();
  if (row < 0 || row >= m_regalos.size()) {
    return;
  }
  m_regalos.removeAt(row);
  refrescarTablaRegalos();
  actualizarResumenUI();
}

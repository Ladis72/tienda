#include "dialogetiquetascatalogo.h"
#include "ui_dialogetiquetascatalogo.h"

#include "base_datos.h"

#include <QColor>
#include <QColorDialog>
#include <QHeaderView>
#include <QListWidgetItem>
#include <QMessageBox>
#include <QPixmap>
#include <QPointer>
#include <QPushButton>
#include <QSqlQuery>
#include <QTableWidgetItem>
#include <memory>

DialogEtiquetasCatalogo::DialogEtiquetasCatalogo(QWidget *parent)
    : QDialog(parent), ui(new Ui::DialogEtiquetasCatalogo) {
  ui->setupUi(this);

  // Asegurar que las tablas existen antes de consultar (idempotente)
  baseDatos::asegurarTablasEtiquetasCatalogo(obtenerDb());

  // Ajustar proporciones iniciales del divisor y anchos de columnas
  ui->splitter->setStretchFactor(0, 3);
  ui->splitter->setStretchFactor(1, 2);
  ui->tableWidgetEtiquetas->horizontalHeader()->setSectionResizeMode(
      0, QHeaderView::Interactive);
  ui->tableWidgetEtiquetas->setColumnWidth(0, 175);
  ui->tableWidgetEtiquetas->setColumnWidth(1, 130);
  ui->tableWidgetEtiquetas->setColumnWidth(2, 135);
  ui->tableWidgetEtiquetas->setColumnWidth(3, 55);
  ui->tableWidgetEtiquetas->setColumnWidth(4, 48);
  ui->tableWidgetEtiquetas->setColumnWidth(5, 48);

  ui->tableWidgetDuplicados->setColumnWidth(0, 210);
  ui->tableWidgetDuplicados->setColumnWidth(1, 48);
  ui->tableWidgetDuplicados->setColumnWidth(2, 210);
  ui->tableWidgetDuplicados->setColumnWidth(3, 48);
  ui->tableWidgetDuplicados->setColumnWidth(4, 80);

  m_wcClient = new WooCommerceClient(WooCommerceClient::cargarConfiguracion(),
                                     this);
  actualizarMuestraColor();
  cargarGrupos();
  cargarTablaEtiquetas();
  cargarCombosFusionManual();
  cargarCombosMasiva();
}

DialogEtiquetasCatalogo::~DialogEtiquetasCatalogo() { delete ui; }

QSqlDatabase DialogEtiquetasCatalogo::obtenerDb() const {
  const QString conn = (conf && !conf->getConexionLocal().isEmpty())
                           ? conf->getConexionLocal()
                           : QStringLiteral("DB");
  return QSqlDatabase::database(conn);
}

int DialogEtiquetasCatalogo::obtenerIdTienda() const {
  return conf ? conf->getIdTienda() : 0;
}

void DialogEtiquetasCatalogo::cargarGrupos() {
  const QString filtroActual = ui->comboFiltroGrupo->currentData().toString();
  const QString grupoEditActual = ui->comboGrupo->currentText();

  const QStringList grupos = GestorEtiquetasCatalogo::listarGrupos(obtenerDb());

  ui->comboFiltroGrupo->blockSignals(true);
  ui->comboFiltroGrupo->clear();
  ui->comboFiltroGrupo->addItem(tr("Todos los grupos"), QString());
  for (const QString &g : grupos) {
    ui->comboFiltroGrupo->addItem(g, g);
  }
  const int idxFiltro = ui->comboFiltroGrupo->findData(filtroActual);
  ui->comboFiltroGrupo->setCurrentIndex(idxFiltro >= 0 ? idxFiltro : 0);
  ui->comboFiltroGrupo->blockSignals(false);

  ui->comboGrupo->clear();
  ui->comboGrupo->addItems(grupos);
  if (!grupoEditActual.trimmed().isEmpty()) {
    ui->comboGrupo->setCurrentText(grupoEditActual);
  }
}

void DialogEtiquetasCatalogo::cargarTablaEtiquetas(
    const QString &seleccionarUuid) {
  const QString texto = ui->lineEditBuscar->text();
  const QString grupo = ui->comboFiltroGrupo->currentData().toString();
  int filtroWeb = -1;
  if (ui->comboFiltroWeb->currentIndex() == 1)
    filtroWeb = 1;
  else if (ui->comboFiltroWeb->currentIndex() == 2)
    filtroWeb = 0;

  const QList<EtiquetaCatalogo> lista =
      GestorEtiquetasCatalogo::listarEtiquetas(obtenerDb(), texto, grupo,
                                               filtroWeb);

  const bool ordenPrev = ui->tableWidgetEtiquetas->isSortingEnabled();
  ui->tableWidgetEtiquetas->setSortingEnabled(false);
  ui->tableWidgetEtiquetas->blockSignals(true);
  ui->tableWidgetEtiquetas->setRowCount(lista.size());

  int filaSeleccionar = -1;
  for (int i = 0; i < lista.size(); ++i) {
    const EtiquetaCatalogo &et = lista.at(i);

    auto *itemNombre = new QTableWidgetItem(et.nombre);
    itemNombre->setData(Qt::UserRole, et.uuid);
    // Pequeño indicador de color de la etiqueta
    QPixmap px(12, 12);
    px.fill(QColor(et.colorHex.isEmpty() ? QStringLiteral("#1976d2")
                                         : et.colorHex));
    itemNombre->setIcon(QIcon(px));
    ui->tableWidgetEtiquetas->setItem(i, 0, itemNombre);

    ui->tableWidgetEtiquetas->setItem(i, 1, new QTableWidgetItem(et.grupo));
    ui->tableWidgetEtiquetas->setItem(i, 2, new QTableWidgetItem(et.slug));

    auto *itemWeb =
        new QTableWidgetItem(et.visibleWeb ? tr("Sí") : tr("Interna"));
    itemWeb->setTextAlignment(Qt::AlignCenter);
    ui->tableWidgetEtiquetas->setItem(i, 3, itemWeb);

    auto *itemArt = new QTableWidgetItem();
    itemArt->setData(Qt::DisplayRole, et.numArticulos);
    itemArt->setTextAlignment(Qt::AlignCenter);
    ui->tableWidgetEtiquetas->setItem(i, 4, itemArt);

    auto *itemAlias = new QTableWidgetItem();
    itemAlias->setData(Qt::DisplayRole, et.numAlias);
    itemAlias->setTextAlignment(Qt::AlignCenter);
    ui->tableWidgetEtiquetas->setItem(i, 5, itemAlias);

    auto *itemWc = new QTableWidgetItem(
        et.wcTagId > 0 ? QString::number(et.wcTagId) : QStringLiteral("-"));
    itemWc->setTextAlignment(Qt::AlignCenter);
    ui->tableWidgetEtiquetas->setItem(i, 6, itemWc);

    if (!seleccionarUuid.isEmpty() && et.uuid == seleccionarUuid) {
      filaSeleccionar = i;
    }
  }

  ui->tableWidgetEtiquetas->blockSignals(false);
  ui->tableWidgetEtiquetas->setSortingEnabled(ordenPrev);

  ui->labelEstado->setText(tr("%1 etiqueta(s) mostrada(s).").arg(lista.size()));

  if (filaSeleccionar >= 0) {
    ui->tableWidgetEtiquetas->selectRow(filaSeleccionar);
  }
}

void DialogEtiquetasCatalogo::cargarCombosFusionManual() {
  const QString origActual = ui->comboOrigenManual->currentData().toString();
  const QString destActual = ui->comboDestinoManual->currentData().toString();

  const QList<EtiquetaCatalogo> todas =
      GestorEtiquetasCatalogo::listarEtiquetas(obtenerDb());

  ui->comboOrigenManual->clear();
  ui->comboDestinoManual->clear();
  for (const EtiquetaCatalogo &et : todas) {
    const QString texto = tr("%1 (%2 art.)").arg(et.nombre).arg(et.numArticulos);
    ui->comboOrigenManual->addItem(texto, et.uuid);
    ui->comboDestinoManual->addItem(texto, et.uuid);
  }

  const int idxO = ui->comboOrigenManual->findData(origActual);
  const int idxD = ui->comboDestinoManual->findData(destActual);
  if (idxO >= 0)
    ui->comboOrigenManual->setCurrentIndex(idxO);
  if (idxD >= 0)
    ui->comboDestinoManual->setCurrentIndex(idxD);

  // Sincronizar también el desplegable de etiqueta destino de asignación masiva
  if (ui->comboMasivaEtiqueta) {
    const QString masActual = ui->comboMasivaEtiqueta->currentData().toString();
    ui->comboMasivaEtiqueta->clear();
    for (const EtiquetaCatalogo &et : todas) {
      ui->comboMasivaEtiqueta->addItem(
          tr("%1 (%2)").arg(et.nombre, et.grupo), et.uuid);
    }
    const int idxM = ui->comboMasivaEtiqueta->findData(masActual);
    if (idxM >= 0)
      ui->comboMasivaEtiqueta->setCurrentIndex(idxM);
  }
}

void DialogEtiquetasCatalogo::cargarCombosMasiva() {
  QSqlDatabase db = obtenerDb();
  if (!db.isValid() || !db.isOpen())
    return;

  ui->comboMasivaFamilia->clear();
  ui->comboMasivaFamilia->addItem(tr("Todas las familias"), 0);
  QSqlQuery qFam(db);
  if (qFam.exec("SELECT id, descripcion FROM familias ORDER BY descripcion ASC")) {
    while (qFam.next()) {
      ui->comboMasivaFamilia->addItem(qFam.value(1).toString(),
                                      qFam.value(0).toInt());
    }
  }

  ui->comboMasivaMarca->clear();
  ui->comboMasivaMarca->addItem(tr("Todos los fabricantes"), 0);
  QSqlQuery qFab(db);
  if (qFab.exec("SELECT id, nombre FROM fabricantes ORDER BY nombre ASC")) {
    while (qFab.next()) {
      ui->comboMasivaMarca->addItem(qFab.value(1).toString(),
                                    qFab.value(0).toInt());
    }
  }

  ui->tableWidgetMasiva->setColumnWidth(0, 120);
  ui->tableWidgetMasiva->setColumnWidth(1, 360);
  ui->tableWidgetMasiva->setColumnWidth(2, 180);
}

void DialogEtiquetasCatalogo::on_btnMasivaBuscar_clicked() {
  QSqlDatabase db = obtenerDb();
  if (!db.isValid() || !db.isOpen())
    return;

  const int idFam = ui->comboMasivaFamilia->currentData().toInt();
  const int idFab = ui->comboMasivaMarca->currentData().toInt();
  const QString txt = ui->lineEditMasivaTexto->text().trimmed();

  QString sql = QStringLiteral(
      "SELECT a.cod, a.descripcion, COALESCE(f.descripcion, ''), "
      "       COALESCE(fab.nombre, '') "
      "FROM articulos a "
      "LEFT JOIN familias f ON a.familia = f.id "
      "LEFT JOIN fabricantes fab ON a.fabricante = fab.id "
      "WHERE 1=1 ");
  QVariantList binds;
  if (idFam > 0) {
    sql += QStringLiteral(" AND a.familia = ? ");
    binds.append(idFam);
  }
  if (idFab > 0) {
    sql += QStringLiteral(" AND a.fabricante = ? ");
    binds.append(idFab);
  }
  if (!txt.isEmpty()) {
    const QString like = QStringLiteral("%") + txt + QStringLiteral("%");
    sql += QStringLiteral(" AND (a.cod LIKE ? OR a.descripcion LIKE ?) ");
    binds.append(like);
    binds.append(like);
  }
  sql += QStringLiteral(" ORDER BY a.descripcion ASC LIMIT 1000");

  QSqlQuery q(db);
  q.prepare(sql);
  for (const QVariant &v : binds)
    q.addBindValue(v);

  ui->tableWidgetMasiva->setRowCount(0);
  int fila = 0;
  if (q.exec()) {
    while (q.next()) {
      ui->tableWidgetMasiva->insertRow(fila);
      ui->tableWidgetMasiva->setItem(
          fila, 0, new QTableWidgetItem(q.value(0).toString()));
      ui->tableWidgetMasiva->setItem(
          fila, 1, new QTableWidgetItem(q.value(1).toString()));
      ui->tableWidgetMasiva->setItem(
          fila, 2, new QTableWidgetItem(q.value(2).toString()));
      ui->tableWidgetMasiva->setItem(
          fila, 3, new QTableWidgetItem(q.value(3).toString()));
      ++fila;
    }
  }
  ui->labelEstado->setText(
      tr("%1 artículo(s) encontrados para asignación masiva.").arg(fila));
}

void DialogEtiquetasCatalogo::on_btnMasivaAsignar_clicked() {
  const int total = ui->tableWidgetMasiva->rowCount();
  const QString etUuid = ui->comboMasivaEtiqueta->currentData().toString();
  const QString etNombre = ui->comboMasivaEtiqueta->currentText();
  if (total == 0 || etUuid.isEmpty()) {
    QMessageBox::information(
        this, tr("Asignación masiva"),
        tr("Filtra artículos y selecciona una etiqueta destino."));
    return;
  }

  if (QMessageBox::question(
          this, tr("Confirmar asignación masiva"),
          tr("¿Asignar la etiqueta <b>%1</b> a los <b>%2</b> artículo(s) filtrados?")
              .arg(etNombre)
              .arg(total)) != QMessageBox::Yes) {
    return;
  }

  QSqlDatabase db = obtenerDb();
  const int idTienda = obtenerIdTienda();
  int ok = 0;
  int err = 0;
  for (int i = 0; i < total; ++i) {
    const QString cod = ui->tableWidgetMasiva->item(i, 0)->text().trimmed();
    if (GestorEtiquetasCatalogo::asignarEtiquetaArticulo(db, cod, etUuid,
                                                         idTienda)) {
      ++ok;
    } else {
      ++err;
    }
  }

  cargarTablaEtiquetas(etUuid);
  cargarCombosFusionManual();
  ui->labelEstado->setText(
      tr("Asignación masiva completada: %1 OK, %2 error(es).").arg(ok).arg(err));
  QMessageBox::information(
      this, tr("Asignación masiva"),
      tr("Etiqueta asignada a %1 artículo(s) (%2 error(es)).").arg(ok).arg(err));
}

void DialogEtiquetasCatalogo::on_btnMasivaQuitar_clicked() {
  const int total = ui->tableWidgetMasiva->rowCount();
  const QString etUuid = ui->comboMasivaEtiqueta->currentData().toString();
  const QString etNombre = ui->comboMasivaEtiqueta->currentText();
  if (total == 0 || etUuid.isEmpty()) {
    QMessageBox::information(
        this, tr("Quitar etiqueta masivamente"),
        tr("Filtra artículos y selecciona una etiqueta."));
    return;
  }

  if (QMessageBox::question(
          this, tr("Confirmar retirada masiva"),
          tr("¿Quitar la etiqueta <b>%1</b> de los <b>%2</b> artículo(s) filtrados?")
              .arg(etNombre)
              .arg(total)) != QMessageBox::Yes) {
    return;
  }

  QSqlDatabase db = obtenerDb();
  const int idTienda = obtenerIdTienda();
  int ok = 0;
  int err = 0;
  for (int i = 0; i < total; ++i) {
    const QString cod = ui->tableWidgetMasiva->item(i, 0)->text().trimmed();
    if (GestorEtiquetasCatalogo::quitarEtiquetaArticulo(db, cod, etUuid,
                                                        idTienda)) {
      ++ok;
    } else {
      ++err;
    }
  }

  cargarTablaEtiquetas(etUuid);
  cargarCombosFusionManual();
  ui->labelEstado->setText(
      tr("Retirada masiva completada: %1 OK, %2 error(es).").arg(ok).arg(err));
  QMessageBox::information(
      this, tr("Retirada masiva"),
      tr("Etiqueta retirada de %1 artículo(s) (%2 error(es)).").arg(ok).arg(err));
}

void DialogEtiquetasCatalogo::cargarAliasSeleccionado() {
  ui->listWidgetAlias->clear();
  const bool haySeleccion = !m_uuidSeleccionado.isEmpty();
  ui->lineEditNuevoAlias->setEnabled(haySeleccion);
  ui->btnAgregarAlias->setEnabled(haySeleccion);
  ui->btnEliminarAlias->setEnabled(false);

  if (!haySeleccion)
    return;

  const QList<AliasEtiqueta> aliases =
      GestorEtiquetasCatalogo::listarAlias(obtenerDb(), m_uuidSeleccionado);
  for (const AliasEtiqueta &a : aliases) {
    auto *item = new QListWidgetItem(
        tr("%1  [%2]").arg(a.alias, a.aliasCanonico), ui->listWidgetAlias);
    item->setData(Qt::UserRole, a.uuid);
  }
}

void DialogEtiquetasCatalogo::limpiarFormulario() {
  m_uuidSeleccionado.clear();
  ui->tableWidgetEtiquetas->clearSelection();
  ui->lineEditNombre->clear();
  ui->comboGrupo->setCurrentIndex(0);
  m_colorActual = QStringLiteral("#1976d2");
  actualizarMuestraColor();
  ui->checkVisibleWeb->setChecked(true);
  ui->btnEliminar->setEnabled(false);
  ui->labelSlugPreview->setText(tr("Slug: - | Clave: -"));
  cargarAliasSeleccionado();
  ui->lineEditNombre->setFocus();
}

void DialogEtiquetasCatalogo::actualizarMuestraColor() {
  ui->labelColorPreview->setStyleSheet(
      QStringLiteral("background-color: %1; border: 1px solid #666;")
          .arg(m_colorActual));
}

void DialogEtiquetasCatalogo::on_btnRefrescar_clicked() {
  cargarGrupos();
  cargarTablaEtiquetas(m_uuidSeleccionado);
  cargarCombosFusionManual();
}

void DialogEtiquetasCatalogo::on_btnSincronizarWoo_clicked() {
  if (!m_wcClient)
    return;

  const WooCommerceConfig cfg = WooCommerceClient::cargarConfiguracion();
  m_wcClient->setConfiguracion(cfg);
  if (!cfg.habilitado || !cfg.tieneCredenciales()) {
    QMessageBox::warning(
        this, tr("WooCommerce no configurado"),
        tr("Activa y configura las credenciales de WooCommerce antes de "
           "sincronizar etiquetas."));
    return;
  }

  ui->btnSincronizarWoo->setEnabled(false);
  ui->labelEstado->setText(tr("Descargando etiquetas de WooCommerce..."));

  QPointer<DialogEtiquetasCatalogo> self(this);
  m_wcClient->listarTodasLasTags(
      [self](bool ok, const QJsonArray &tags, const QString &error) {
        if (!self)
          return;
        if (!ok) {
          self->ui->btnSincronizarWoo->setEnabled(true);
          self->ui->labelEstado->setText(tr("Error al leer WooCommerce."));
          QMessageBox::warning(self, tr("Error de WooCommerce"), error);
          return;
        }

        QSqlDatabase db = self->obtenerDb();
        const int idTienda = self->obtenerIdTienda();
        int enlazadas = 0;
        int porAlias = 0;
        int importadas = 0;
        int errores = 0;

        for (const QJsonValue &val : tags) {
          const QJsonObject obj = val.toObject();
          const int wcId = obj.value(QStringLiteral("id")).toInt();
          const QString nombre =
              obj.value(QStringLiteral("name")).toString().trimmed();
          const QString slug =
              obj.value(QStringLiteral("slug")).toString().trimmed();
          QString accion;
          QString err;
          if (GestorEtiquetasCatalogo::sincronizarTagRemoto(
                  db, wcId, nombre, slug, idTienda, &accion, &err)) {
            if (accion == QLatin1String("enlazada"))
              ++enlazadas;
            else if (accion == QLatin1String("alias"))
              ++porAlias;
            else if (accion == QLatin1String("creada"))
              ++importadas;
          } else {
            ++errores;
          }
        }

        self->subirTagsLocalesPendientes(enlazadas, porAlias, importadas,
                                         errores);
      });
}

void DialogEtiquetasCatalogo::subirTagsLocalesPendientes(int enlazadas,
                                                         int porAlias,
                                                         int importadas,
                                                         int erroresRemotos) {
  const QList<EtiquetaCatalogo> locales =
      GestorEtiquetasCatalogo::listarEtiquetas(obtenerDb(), QString(),
                                               QString(), 1);
  QList<EtiquetaCatalogo> pendientes;
  for (const EtiquetaCatalogo &et : locales) {
    if (et.visibleWeb && et.wcTagId <= 0)
      pendientes.append(et);
  }

  if (pendientes.isEmpty()) {
    ui->btnSincronizarWoo->setEnabled(true);
    cargarGrupos();
    cargarTablaEtiquetas(m_uuidSeleccionado);
    cargarCombosFusionManual();
    const QString resumen =
        tr("Sincronización completada: %1 enlazada(s), %2 por alias, "
           "%3 importada(s), 0 creada(s) en web, %4 error(es).")
            .arg(enlazadas)
            .arg(porAlias)
            .arg(importadas)
            .arg(erroresRemotos);
    ui->labelEstado->setText(resumen);
    QMessageBox::information(this, tr("Etiquetas WooCommerce"), resumen);
    return;
  }

  auto restantes = std::make_shared<int>(pendientes.size());
  auto creadas = std::make_shared<int>(0);
  auto erroresSubida = std::make_shared<int>(erroresRemotos);
  QPointer<DialogEtiquetasCatalogo> self(this);

  ui->labelEstado->setText(
      tr("Creando %1 etiqueta(s) en WooCommerce...").arg(pendientes.size()));

  for (const EtiquetaCatalogo &et : pendientes) {
    const QString uuid = et.uuid;
    m_wcClient->crearTag(
        et.nombre, et.slug,
        [self, uuid, restantes, creadas, erroresSubida, enlazadas, porAlias,
         importadas](const WooCommerceRespuesta &resp) {
          if (!self)
            return;
          if (resp.ok) {
            const int nuevoId =
                resp.json.object().value(QStringLiteral("id")).toInt();
            if (nuevoId > 0) {
              GestorEtiquetasCatalogo::actualizarWcTagId(self->obtenerDb(),
                                                         uuid, nuevoId);
              ++(*creadas);
            } else {
              ++(*erroresSubida);
            }
          } else {
            ++(*erroresSubida);
          }

          --(*restantes);
          if (*restantes == 0) {
            self->ui->btnSincronizarWoo->setEnabled(true);
            self->cargarGrupos();
            self->cargarTablaEtiquetas(self->m_uuidSeleccionado);
            self->cargarCombosFusionManual();
            const QString resumen =
                tr("Sincronización completada: %1 enlazada(s), %2 por alias, "
                   "%3 importada(s), %4 creada(s) en web, %5 error(es).")
                    .arg(enlazadas)
                    .arg(porAlias)
                    .arg(importadas)
                    .arg(*creadas)
                    .arg(*erroresSubida);
            self->ui->labelEstado->setText(resumen);
            QMessageBox::information(self, tr("Etiquetas WooCommerce"),
                                     resumen);
          }
        });
  }
}

void DialogEtiquetasCatalogo::on_lineEditBuscar_textChanged(const QString &) {
  cargarTablaEtiquetas(m_uuidSeleccionado);
}

void DialogEtiquetasCatalogo::on_comboFiltroGrupo_currentIndexChanged(int) {
  cargarTablaEtiquetas(m_uuidSeleccionado);
}

void DialogEtiquetasCatalogo::on_comboFiltroWeb_currentIndexChanged(int) {
  cargarTablaEtiquetas(m_uuidSeleccionado);
}

void DialogEtiquetasCatalogo::on_tableWidgetEtiquetas_itemSelectionChanged() {
  const auto items = ui->tableWidgetEtiquetas->selectedItems();
  if (items.isEmpty()) {
    m_uuidSeleccionado.clear();
    ui->btnEliminar->setEnabled(false);
    cargarAliasSeleccionado();
    return;
  }

  const int row = items.first()->row();
  const QString uuid =
      ui->tableWidgetEtiquetas->item(row, 0)->data(Qt::UserRole).toString();
  const EtiquetaCatalogo et =
      GestorEtiquetasCatalogo::obtenerEtiquetaPorUuid(obtenerDb(), uuid);
  if (et.uuid.isEmpty())
    return;

  m_uuidSeleccionado = et.uuid;
  ui->lineEditNombre->setText(et.nombre);
  ui->comboGrupo->setCurrentText(et.grupo);
  m_colorActual =
      et.colorHex.isEmpty() ? QStringLiteral("#1976d2") : et.colorHex;
  actualizarMuestraColor();
  ui->checkVisibleWeb->setChecked(et.visibleWeb);
  ui->btnEliminar->setEnabled(true);
  cargarAliasSeleccionado();
}

void DialogEtiquetasCatalogo::on_lineEditNombre_textChanged(
    const QString &texto) {
  const QString slug = GestorEtiquetasCatalogo::generarSlug(texto);
  const QString clave = GestorEtiquetasCatalogo::normalizarClaveCanonica(texto);
  ui->labelSlugPreview->setText(
      tr("Slug: %1 | Clave: %2")
          .arg(slug.isEmpty() ? QStringLiteral("-") : slug,
               clave.isEmpty() ? QStringLiteral("-") : clave));
}

void DialogEtiquetasCatalogo::on_btnColor_clicked() {
  const QColor elegido =
      QColorDialog::getColor(QColor(m_colorActual), this,
                             tr("Elegir color de etiqueta"));
  if (elegido.isValid()) {
    m_colorActual = elegido.name(QColor::HexRgb);
    actualizarMuestraColor();
  }
}

void DialogEtiquetasCatalogo::on_btnNueva_clicked() { limpiarFormulario(); }

void DialogEtiquetasCatalogo::on_btnGuardar_clicked() {
  const QString nombre = ui->lineEditNombre->text().trimmed();
  const QString grupo = ui->comboGrupo->currentText().trimmed();
  const bool visibleWeb = ui->checkVisibleWeb->isChecked();

  if (nombre.isEmpty()) {
    QMessageBox::warning(this, tr("Etiqueta vacía"),
                         tr("Introduce un nombre para la etiqueta."));
    return;
  }

  QSqlDatabase db = obtenerDb();

  // Control anti-duplicados (clave canónica, sinónimos/alias y similitud léxica)
  const CoincidenciaEtiqueta coinc =
      GestorEtiquetasCatalogo::buscarCoincidencia(db, nombre, m_uuidSeleccionado,
                                                  0.78);

  if (coinc.tipo == TipoCoincidenciaEtiqueta::Exacta) {
    QMessageBox::information(
        this, tr("Etiqueta ya existente"),
        tr("Ya existe una etiqueta equivalente: <b>%1</b>.\n"
           "No es necesario crear un duplicado.")
            .arg(coinc.etiqueta.nombre));
    cargarTablaEtiquetas(coinc.etiqueta.uuid);
    return;
  }

  if (coinc.tipo == TipoCoincidenciaEtiqueta::Alias) {
    QMessageBox::information(
        this, tr("Sinónimo ya registrado"),
        tr("El término <b>%1</b> ya está registrado como sinónimo de <b>%2</b>.")
            .arg(coinc.aliasCoincidente, coinc.etiqueta.nombre));
    cargarTablaEtiquetas(coinc.etiqueta.uuid);
    return;
  }

  if (coinc.tipo == TipoCoincidenciaEtiqueta::SimilarLexica) {
    QMessageBox box(this);
    box.setIcon(QMessageBox::Question);
    box.setWindowTitle(tr("Posible etiqueta duplicada"));
    const QString detalle =
        coinc.aliasCoincidente.isEmpty()
            ? tr("Se parece un <b>%1%</b> a la etiqueta existente <b>%2</b>.")
                  .arg(qRound(coinc.similitud * 100.0))
                  .arg(coinc.etiqueta.nombre)
            : tr("Se parece un <b>%1%</b> al sinónimo <b>%2</b> de <b>%3</b>.")
                  .arg(qRound(coinc.similitud * 100.0))
                  .arg(coinc.aliasCoincidente, coinc.etiqueta.nombre);
    box.setText(detalle + tr("<br><br>¿Qué deseas hacer?"));

    QPushButton *btnUsar =
        box.addButton(tr("Usar existente"), QMessageBox::AcceptRole);
    QPushButton *btnAlias =
        box.addButton(tr("Guardar como alias"), QMessageBox::ActionRole);
    QPushButton *btnCrear =
        box.addButton(tr("Crear distinta"), QMessageBox::DestructiveRole);
    box.addButton(QMessageBox::Cancel);
    box.exec();

    if (box.clickedButton() == btnUsar) {
      cargarTablaEtiquetas(coinc.etiqueta.uuid);
      return;
    }
    if (box.clickedButton() == btnAlias) {
      QString err;
      if (GestorEtiquetasCatalogo::agregarAlias(db, coinc.etiqueta.uuid, nombre,
                                                obtenerIdTienda(), &err)) {
        ui->labelEstado->setText(
            tr("Sinónimo '%1' añadido a '%2'.")
                .arg(nombre, coinc.etiqueta.nombre));
        cargarTablaEtiquetas(coinc.etiqueta.uuid);
      } else {
        QMessageBox::warning(this, tr("Error al añadir alias"), err);
      }
      return;
    }
    if (box.clickedButton() != btnCrear) {
      return;
    }
  }

  QString err;
  if (m_uuidSeleccionado.isEmpty()) {
    QString nuevoUuid;
    if (!GestorEtiquetasCatalogo::crearEtiqueta(
            db, nombre, grupo, m_colorActual, visibleWeb, obtenerIdTienda(),
            &nuevoUuid, &err)) {
      QMessageBox::warning(this, tr("Error al crear etiqueta"), err);
      return;
    }
    m_uuidSeleccionado = nuevoUuid;
    ui->labelEstado->setText(tr("Etiqueta '%1' creada.").arg(nombre));
  } else {
    if (!GestorEtiquetasCatalogo::actualizarEtiqueta(
            db, m_uuidSeleccionado, nombre, grupo, m_colorActual, visibleWeb,
            &err)) {
      QMessageBox::warning(this, tr("Error al actualizar etiqueta"), err);
      return;
    }
    ui->labelEstado->setText(tr("Etiqueta '%1' actualizada.").arg(nombre));
  }

  cargarGrupos();
  cargarTablaEtiquetas(m_uuidSeleccionado);
  cargarCombosFusionManual();
}

void DialogEtiquetasCatalogo::on_btnEliminar_clicked() {
  if (m_uuidSeleccionado.isEmpty())
    return;

  const EtiquetaCatalogo et = GestorEtiquetasCatalogo::obtenerEtiquetaPorUuid(
      obtenerDb(), m_uuidSeleccionado);
  if (et.uuid.isEmpty())
    return;

  if (QMessageBox::question(
          this, tr("Eliminar etiqueta"),
          tr("¿Seguro que deseas eliminar la etiqueta <b>%1</b>?\n"
             "Se quitará también de los artículos asociados y se propagará a "
             "las demás tiendas en la próxima sincronización.")
              .arg(et.nombre)) != QMessageBox::Yes) {
    return;
  }

  QString err;
  if (!GestorEtiquetasCatalogo::desactivarEtiqueta(obtenerDb(),
                                                   m_uuidSeleccionado, &err)) {
    QMessageBox::warning(this, tr("Error al eliminar"), err);
    return;
  }

  limpiarFormulario();
  cargarGrupos();
  cargarTablaEtiquetas();
  cargarCombosFusionManual();
  cargarCombosMasiva();
}

void DialogEtiquetasCatalogo::on_btnAgregarAlias_clicked() {
  if (m_uuidSeleccionado.isEmpty())
    return;

  const QString alias = ui->lineEditNuevoAlias->text().trimmed();
  if (alias.isEmpty())
    return;

  QString err;
  if (!GestorEtiquetasCatalogo::agregarAlias(obtenerDb(), m_uuidSeleccionado,
                                             alias, obtenerIdTienda(), &err)) {
    QMessageBox::warning(this, tr("No se pudo añadir el sinónimo"), err);
    return;
  }

  ui->lineEditNuevoAlias->clear();
  cargarAliasSeleccionado();
  cargarTablaEtiquetas(m_uuidSeleccionado);
}

void DialogEtiquetasCatalogo::on_lineEditNuevoAlias_returnPressed() {
  on_btnAgregarAlias_clicked();
}

void DialogEtiquetasCatalogo::on_listWidgetAlias_itemSelectionChanged() {
  ui->btnEliminarAlias->setEnabled(
      !ui->listWidgetAlias->selectedItems().isEmpty());
}

void DialogEtiquetasCatalogo::on_btnEliminarAlias_clicked() {
  const auto items = ui->listWidgetAlias->selectedItems();
  if (items.isEmpty())
    return;

  const QString aliasUuid = items.first()->data(Qt::UserRole).toString();
  QString err;
  if (!GestorEtiquetasCatalogo::eliminarAlias(obtenerDb(), aliasUuid, &err)) {
    QMessageBox::warning(this, tr("Error al quitar sinónimo"), err);
    return;
  }

  cargarAliasSeleccionado();
  cargarTablaEtiquetas(m_uuidSeleccionado);
}

void DialogEtiquetasCatalogo::on_btnDetectarDuplicados_clicked() {
  const double umbral = ui->spinUmbral->value() / 100.0;
  m_paresDuplicados =
      GestorEtiquetasCatalogo::detectarPosiblesDuplicados(obtenerDb(), umbral);

  ui->tableWidgetDuplicados->setRowCount(m_paresDuplicados.size());
  for (int i = 0; i < m_paresDuplicados.size(); ++i) {
    const ParDuplicadoEtiqueta &par = m_paresDuplicados.at(i);
    ui->tableWidgetDuplicados->setItem(
        i, 0, new QTableWidgetItem(par.origen.nombre));

    auto *itemArtO =
        new QTableWidgetItem(QString::number(par.origen.numArticulos));
    itemArtO->setTextAlignment(Qt::AlignCenter);
    ui->tableWidgetDuplicados->setItem(i, 1, itemArtO);

    ui->tableWidgetDuplicados->setItem(
        i, 2, new QTableWidgetItem(par.destino.nombre));

    auto *itemArtD =
        new QTableWidgetItem(QString::number(par.destino.numArticulos));
    itemArtD->setTextAlignment(Qt::AlignCenter);
    ui->tableWidgetDuplicados->setItem(i, 3, itemArtD);

    auto *itemSim = new QTableWidgetItem(
        QStringLiteral("%1%").arg(qRound(par.similitud * 100.0)));
    itemSim->setTextAlignment(Qt::AlignCenter);
    ui->tableWidgetDuplicados->setItem(i, 4, itemSim);

    ui->tableWidgetDuplicados->setItem(i, 5, new QTableWidgetItem(par.motivo));
  }

  ui->btnFusionarSeleccion->setEnabled(false);
  ui->labelEstado->setText(
      tr("%1 posible(s) duplicado(s) detectado(s).")
          .arg(m_paresDuplicados.size()));
}

void DialogEtiquetasCatalogo::on_tableWidgetDuplicados_itemSelectionChanged() {
  ui->btnFusionarSeleccion->setEnabled(
      !ui->tableWidgetDuplicados->selectedItems().isEmpty());
}

void DialogEtiquetasCatalogo::ejecutarFusionConConfirmacion(
    const QString &uuidOrigen, const QString &nombreOrigen,
    const QString &uuidDestino, const QString &nombreDestino) {
  if (uuidOrigen.isEmpty() || uuidDestino.isEmpty() ||
      uuidOrigen == uuidDestino) {
    QMessageBox::warning(this, tr("Fusión no válida"),
                         tr("Selecciona dos etiquetas distintas para fusionar."));
    return;
  }

  if (QMessageBox::question(
          this, tr("Confirmar fusión"),
          tr("¿Fusionar <b>%1</b> dentro de <b>%2</b>?\n\n"
             "• Todos los artículos pasarán a usar '%2'.\n"
             "• '%1' quedará registrada como sinónimo para evitar que vuelva a "
             "crearse.")
              .arg(nombreOrigen, nombreDestino)) != QMessageBox::Yes) {
    return;
  }

  QString err;
  if (!GestorEtiquetasCatalogo::fusionarEtiquetas(
          obtenerDb(), uuidOrigen, uuidDestino, obtenerIdTienda(), &err)) {
    QMessageBox::warning(this, tr("Error en la fusión"), err);
    return;
  }

  ui->labelEstado->setText(
      tr("Fusionada '%1' → '%2'.").arg(nombreOrigen, nombreDestino));
  cargarGrupos();
  cargarTablaEtiquetas(uuidDestino);
  cargarCombosFusionManual();
  on_btnDetectarDuplicados_clicked();
}

void DialogEtiquetasCatalogo::on_btnFusionarSeleccion_clicked() {
  const auto items = ui->tableWidgetDuplicados->selectedItems();
  if (items.isEmpty())
    return;

  const int row = items.first()->row();
  if (row < 0 || row >= m_paresDuplicados.size())
    return;

  const ParDuplicadoEtiqueta &par = m_paresDuplicados.at(row);
  ejecutarFusionConConfirmacion(par.origen.uuid, par.origen.nombre,
                                par.destino.uuid, par.destino.nombre);
}

void DialogEtiquetasCatalogo::on_btnFusionarManual_clicked() {
  const QString uuidOrigen = ui->comboOrigenManual->currentData().toString();
  const QString uuidDestino = ui->comboDestinoManual->currentData().toString();
  const EtiquetaCatalogo orig =
      GestorEtiquetasCatalogo::obtenerEtiquetaPorUuid(obtenerDb(), uuidOrigen);
  const EtiquetaCatalogo dest =
      GestorEtiquetasCatalogo::obtenerEtiquetaPorUuid(obtenerDb(), uuidDestino);
  ejecutarFusionConConfirmacion(orig.uuid, orig.nombre, dest.uuid, dest.nombre);
}

void DialogEtiquetasCatalogo::on_btnCerrar_clicked() { accept(); }


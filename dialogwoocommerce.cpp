#include "dialogwoocommerce.h"
#include "ui_dialogwoocommerce.h"
#include "configuracion.h"
#include "dialogconfigwoocommerce.h"

#include <QColor>
#include <QDate>
#include <QDateTime>
#include <QHash>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonObject>
#include <QMessageBox>
#include <QPointer>
#include <QRegularExpression>
#include <QSet>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QSqlRecord>
#include <QTableWidgetItem>
#include <QtGlobal>

extern Configuracion *conf;

namespace {

QString recortar(const QString &s, int maxLen) {
  const QString t = s.trimmed();
  return (maxLen > 0 && t.length() > maxLen) ? t.left(maxLen) : t;
}

QVariant nullableRecortado(const QString &s, int maxLen) {
  const QString t = recortar(s, maxLen);
  return t.isEmpty() ? QVariant(QMetaType(QMetaType::QString)) : QVariant(t);
}

QString leerMeta(const QJsonObject &obj, const QString &clave) {
  const QJsonArray meta = obj.value(QLatin1String("meta_data")).toArray();
  for (const QJsonValue &v : meta) {
    const QJsonObject item = v.toObject();
    if (item.value(QLatin1String("key")).toString() == clave) {
      return item.value(QLatin1String("value")).toString().trimmed();
    }
  }
  return QString();
}

} // namespace

DialogWooCommerce::DialogWooCommerce(QWidget *parent)
    : QDialog(parent),
      ui(new Ui::DialogWooCommerce),
      m_wcClient(new WooCommerceClient(this)) {
  ui->setupUi(this);

  // Configurar valores internos para el combo de estados de pedido
  ui->comboBoxEstadoPedido->setItemData(0, QStringLiteral("any"));
  ui->comboBoxEstadoPedido->setItemData(1, QStringLiteral("pending"));
  ui->comboBoxEstadoPedido->setItemData(2, QStringLiteral("processing"));
  ui->comboBoxEstadoPedido->setItemData(3, QStringLiteral("on-hold"));
  ui->comboBoxEstadoPedido->setItemData(4, QStringLiteral("completed"));
  ui->comboBoxEstadoPedido->setItemData(5, QStringLiteral("cancelled"));

  // Valores internos para el combo de filtros de clientes
  ui->comboBoxFiltroClientesSync->setItemData(0, QStringLiteral("todos"));
  ui->comboBoxFiltroClientesSync->setItemData(1, QStringLiteral("pendientes"));
  ui->comboBoxFiltroClientesSync->setItemData(2, QStringLiteral("nuevo_web"));
  ui->comboBoxFiltroClientesSync->setItemData(3, QStringLiteral("solo_tpv"));
  ui->comboBoxFiltroClientesSync->setItemData(4, QStringLiteral("diferencias"));
  ui->comboBoxFiltroClientesSync->setItemData(5, QStringLiteral("enlazado"));
  ui->comboBoxFiltroClientesSync->setItemData(6, QStringLiteral("sin_email"));

  // Fecha por defecto de pedidos: 30 días atrás (formato yyyy-MM-dd)
  ui->dateEditPedidosDesde->setDate(QDate::currentDate().addDays(-30));
  connect(ui->checkBoxFiltrarFechaPedidos, &QCheckBox::toggled,
          ui->dateEditPedidosDesde, &QDateEdit::setEnabled);

  // Búsquedas con Enter y filtros locales reactivos
  connect(ui->lineEditBuscarWeb, &QLineEdit::returnPressed, this,
          &DialogWooCommerce::on_pushButtonRefrescarWeb_clicked);
  connect(ui->lineEditBuscarLocal, &QLineEdit::returnPressed, this,
          &DialogWooCommerce::on_pushButtonRefrescarLocal_clicked);
  connect(ui->checkBoxSoloDisponiblesOnline, &QCheckBox::toggled, this,
          &DialogWooCommerce::on_pushButtonRefrescarLocal_clicked);

  // Filtros reactivos en pestaña de sincronización de clientes
  connect(ui->lineEditBuscarClientesSync, &QLineEdit::textChanged, this,
          [this]() { pintarTablaClientesSync(); });
  connect(ui->comboBoxFiltroClientesSync,
          qOverload<int>(&QComboBox::currentIndexChanged), this,
          [this]() { pintarTablaClientesSync(); });
  connect(ui->tableWidgetClientesSync, &QTableWidget::itemChanged, this,
          [this](QTableWidgetItem *item) {
            if (m_pintandoTablaClientes || !item || item->column() != 0)
              return;
            const int idx = item->data(Qt::UserRole).toInt();
            if (idx >= 0 && idx < m_filasClientes.size()) {
              m_filasClientes[idx].seleccionado =
                  (item->checkState() == Qt::Checked);
            }
          });

  // Solo administradores pueden abrir la configuración de credenciales
  const bool esAdmin = (conf && conf->getRol() == 0);
  ui->pushButtonConfigurar->setEnabled(esAdmin);
  if (!esAdmin) {
    ui->pushButtonConfigurar->setToolTip(
        tr("Solo los administradores pueden modificar la configuración de WooCommerce."));
  }

  configurarTablas();
  cargarArticulosLocales();
  recargarConfiguracion(true);
}

DialogWooCommerce::~DialogWooCommerce() {
  delete ui;
}

void DialogWooCommerce::seleccionarPestanaClientes() {
  if (ui && ui->tabWidgetWooCommerce && ui->tabClientesSync) {
    ui->tabWidgetWooCommerce->setCurrentWidget(ui->tabClientesSync);
  }
}

/**
 * @brief Define columnas y políticas de redimensionado para las cuatro tablas del panel.
 */
void DialogWooCommerce::configurarTablas() {
  // Tabla 1: Catálogo Web
  ui->tableWidgetProductosWeb->setColumnCount(7);
  ui->tableWidgetProductosWeb->setHorizontalHeaderLabels(
      {tr("ID"), tr("SKU"), tr("Nombre"), tr("Precio (€)"), tr("Oferta (€)"),
       tr("Stock"), tr("Estado")});
  ui->tableWidgetProductosWeb->horizontalHeader()->setSectionResizeMode(
      2, QHeaderView::Stretch);
  ui->tableWidgetProductosWeb->verticalHeader()->setVisible(false);

  // Tabla 2: Artículos Locales para Web
  ui->tableWidgetArticulosLocales->setColumnCount(10);
  ui->tableWidgetArticulosLocales->setHorizontalHeaderLabels(
      {tr("Código"), tr("Nombre Web / TPV"), tr("Precio Base (€)"),
       tr("Dto. (%)"), tr("Precio Final (€)"), tr("Stock Local"),
       tr("Reserva"), tr("Stock Web Est."), tr("Peso (g)"), tr("Opciones")});
  ui->tableWidgetArticulosLocales->horizontalHeader()->setSectionResizeMode(
      1, QHeaderView::Stretch);
  ui->tableWidgetArticulosLocales->verticalHeader()->setVisible(false);

  // Tabla 3: Pedidos Online
  ui->tableWidgetPedidosWeb->setColumnCount(7);
  ui->tableWidgetPedidosWeb->setHorizontalHeaderLabels(
      {tr("Nº Pedido"), tr("Fecha"), tr("Cliente"), tr("Estado"),
       tr("Artículos"), tr("Total (€)"), tr("Método Pago")});
  ui->tableWidgetPedidosWeb->horizontalHeader()->setSectionResizeMode(
      2, QHeaderView::Stretch);
  ui->tableWidgetPedidosWeb->verticalHeader()->setVisible(false);

  // Tabla 4: Clientes (Web ↔ TPV)
  ui->tableWidgetClientesSync->setColumnCount(8);
  ui->tableWidgetClientesSync->setHorizontalHeaderLabels(
      {tr("Estado"), tr("ID TPV"), tr("WC ID"), tr("Nombre y Apellidos"),
       tr("Email"), tr("Teléfono"), tr("Dto. (%)"), tr("Enlace / Diferencias")});
  ui->tableWidgetClientesSync->horizontalHeader()->setSectionResizeMode(
      3, QHeaderView::Interactive);
  ui->tableWidgetClientesSync->horizontalHeader()->setSectionResizeMode(
      7, QHeaderView::Stretch);
  ui->tableWidgetClientesSync->verticalHeader()->setVisible(false);
}

/**
 * @brief Recarga la configuración desde tienda.ini y opcionalmente comprueba la conexión en vivo.
 */
void DialogWooCommerce::recargarConfiguracion(bool probarEnVivo) {
  const WooCommerceConfig cfg = WooCommerceClient::cargarConfiguracion();
  m_wcClient->setConfiguracion(cfg);

  // Sincronizar el filtro inicial de pedidos con el estado por defecto configurado
  const int idxEstadoDef =
      ui->comboBoxEstadoPedido->findData(cfg.estadoPedidoDefecto);
  if (idxEstadoDef >= 0) {
    ui->comboBoxEstadoPedido->setCurrentIndex(idxEstadoDef);
  }

  // Respetar el interruptor de sincronización bidireccional de clientes
  const bool permiteSubida = cfg.syncClientesBidireccional;
  ui->pushButtonSubirClientes->setEnabled(permiteSubida);
  ui->pushButtonSubirClientes->setToolTip(
      permiteSubida
          ? tr("Sube o actualiza en WooCommerce los clientes marcados con email válido.")
          : tr("Desactivado en Configuración → WooCommerce → Clientes y Pedidos."));

  const QString urlTxt =
      cfg.urlTienda.isEmpty() ? tr("(sin URL)") : cfg.urlTienda;

  if (!cfg.habilitado) {
    ui->labelEstadoConexion->setText(
        tr("Integración desactivada · %1").arg(urlTxt));
    ui->labelMensajeEstado->setText(
        tr("Activa la integración y añade las claves API en 'Configurar...' para consultar o sincronizar con WooCommerce."));
    return;
  }

  if (!cfg.tieneCredenciales()) {
    ui->labelEstadoConexion->setText(
        tr("Faltan credenciales API · %1").arg(urlTxt));
    ui->labelMensajeEstado->setText(
        tr("Introduce Consumer Key y Consumer Secret en 'Configurar...'."));
    return;
  }

  ui->labelEstadoConexion->setText(tr("Configurado · %1").arg(urlTxt));
  if (probarEnVivo) {
    on_pushButtonProbarConexion_clicked();
  }
}

void DialogWooCommerce::on_pushButtonProbarConexion_clicked() {
  const WooCommerceConfig cfg = m_wcClient->configuracion();
  if (!cfg.tieneCredenciales()) {
    ui->labelEstadoConexion->setText(
        tr("Faltan credenciales API para probar la conexión."));
    ui->labelMensajeEstado->setText(
        tr("Pulsa 'Configurar...' para introducir URL, Consumer Key y Consumer Secret."));
    return;
  }

  ui->pushButtonProbarConexion->setEnabled(false);
  ui->labelEstadoConexion->setText(
      tr("Comprobando conexión con %1...").arg(cfg.urlTienda));

  QPointer<DialogWooCommerce> self(this);
  m_wcClient->probarConexion([self, cfg](const WooCommerceRespuesta &resp) {
    if (!self)
      return;
    self->ui->pushButtonProbarConexion->setEnabled(true);
    if (resp.ok) {
      QString texto =
          tr("✅ Conectado a %1 (%2)").arg(cfg.urlTienda, resp.rutaApiUsada);
      if (resp.totalItems >= 0) {
        texto += tr(" · %1 producto(s) en catálogo web").arg(resp.totalItems);
      }
      self->ui->labelEstadoConexion->setText(texto);
      self->ui->labelMensajeEstado->setText(
          tr("Conexión verificada correctamente."));
    } else {
      self->ui->labelEstadoConexion->setText(
          tr("❌ Error de conexión con %1").arg(cfg.urlTienda));
      self->ui->labelMensajeEstado->setText(resp.error);
    }
  });
}

void DialogWooCommerce::on_pushButtonConfigurar_clicked() {
  // Evitar anidación infinita ocultando el botón "Abrir Panel" dentro del diálogo de configuración
  DialogConfigWooCommerce dlg(this, false);
  if (dlg.exec() == QDialog::Accepted) {
    recargarConfiguracion(true);
  }
}

// ── Pestaña 1: Catálogo Web ──

void DialogWooCommerce::on_pushButtonRefrescarWeb_clicked() {
  cargarCatalogoWeb(1);
}

void DialogWooCommerce::on_pushButtonPrevWeb_clicked() {
  if (m_paginaWebActual > 1) {
    cargarCatalogoWeb(m_paginaWebActual - 1);
  }
}

void DialogWooCommerce::on_pushButtonNextWeb_clicked() {
  if (m_paginaWebActual < m_totalPaginasWeb) {
    cargarCatalogoWeb(m_paginaWebActual + 1);
  }
}

void DialogWooCommerce::cargarCatalogoWeb(int pagina) {
  const WooCommerceConfig cfg = m_wcClient->configuracion();
  if (!cfg.habilitado || !cfg.tieneCredenciales()) {
    ui->labelMensajeEstado->setText(
        tr("La integración con WooCommerce no está habilitada o faltan las claves API."));
    return;
  }

  ui->pushButtonRefrescarWeb->setEnabled(false);
  ui->pushButtonPrevWeb->setEnabled(false);
  ui->pushButtonNextWeb->setEnabled(false);
  ui->labelMensajeEstado->setText(
      tr("Consultando catálogo web (página %1)...").arg(pagina));

  const QString busqueda = ui->lineEditBuscarWeb->text().trimmed();
  QPointer<DialogWooCommerce> self(this);
  m_wcClient->listarProductos(
      pagina, 50, busqueda, QString(),
      [self, pagina](const WooCommerceRespuesta &resp) {
        if (!self)
          return;
        self->ui->pushButtonRefrescarWeb->setEnabled(true);

        if (!resp.ok) {
          self->ui->labelMensajeEstado->setText(
              tr("Error al cargar catálogo web: %1").arg(resp.error));
          return;
        }

        const QJsonArray arr = resp.json.array();
        self->m_paginaWebActual = pagina;
        self->m_totalPaginasWeb = qMax(1, resp.totalPaginas);

        self->ui->tableWidgetProductosWeb->setRowCount(arr.size());
        for (int i = 0; i < arr.size(); ++i) {
          const QJsonObject p = arr.at(i).toObject();
          const QString idStr = QString::number(p.value("id").toInt());
          const QString sku = p.value("sku").toString();
          const QString nombre = p.value("name").toString();
          const QString precio = p.value("regular_price").toString();
          const QString oferta = p.value("sale_price").toString();
          const QJsonValue stockVal = p.value("stock_quantity");
          const QString stockTxt =
              stockVal.isNull() || stockVal.isUndefined()
                  ? QStringLiteral("-")
                  : QString::number(stockVal.toInt());
          const QString estado =
              traducirEstadoProducto(p.value("status").toString());

          auto *itemId = new QTableWidgetItem(idStr);
          itemId->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
          auto *itemPrecio = new QTableWidgetItem(
              precio.isEmpty() ? QStringLiteral("-") : precio);
          itemPrecio->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
          auto *itemOferta = new QTableWidgetItem(
              oferta.isEmpty() ? QStringLiteral("-") : oferta);
          itemOferta->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
          auto *itemStock = new QTableWidgetItem(stockTxt);
          itemStock->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);

          self->ui->tableWidgetProductosWeb->setItem(i, 0, itemId);
          self->ui->tableWidgetProductosWeb->setItem(
              i, 1, new QTableWidgetItem(sku));
          self->ui->tableWidgetProductosWeb->setItem(
              i, 2, new QTableWidgetItem(nombre));
          self->ui->tableWidgetProductosWeb->setItem(i, 3, itemPrecio);
          self->ui->tableWidgetProductosWeb->setItem(i, 4, itemOferta);
          self->ui->tableWidgetProductosWeb->setItem(i, 5, itemStock);
          self->ui->tableWidgetProductosWeb->setItem(
              i, 6, new QTableWidgetItem(estado));
        }

        self->ui->tableWidgetProductosWeb->resizeColumnsToContents();
        self->ui->tableWidgetProductosWeb->horizontalHeader()
            ->setSectionResizeMode(2, QHeaderView::Stretch);

        const int totalTxt = (resp.totalItems >= 0) ? resp.totalItems : arr.size();
        self->ui->labelResumenWeb->setText(tr("%1 producto(s)").arg(totalTxt));
        self->ui->labelPaginaWeb->setText(tr("Página %1 / %2")
                                              .arg(self->m_paginaWebActual)
                                              .arg(self->m_totalPaginasWeb));
        self->ui->pushButtonPrevWeb->setEnabled(self->m_paginaWebActual > 1);
        self->ui->pushButtonNextWeb->setEnabled(
            self->m_paginaWebActual < self->m_totalPaginasWeb);
        self->ui->labelMensajeEstado->setText(
            tr("Catálogo web actualizado (%1 fila(s) en esta página).")
                .arg(arr.size()));
      });
}

// ── Pestaña 2: Artículos Locales para Web ──

void DialogWooCommerce::on_pushButtonRefrescarLocal_clicked() {
  cargarArticulosLocales();
}

void DialogWooCommerce::cargarArticulosLocales() {
  if (!conf) {
    ui->labelResumenLocal->setText(tr("Sin configuración"));
    return;
  }

  QSqlDatabase db = QSqlDatabase::database(conf->getConexionLocal());
  if (!db.isValid() || !db.isOpen()) {
    ui->labelResumenLocal->setText(tr("BD local no disponible"));
    ui->labelMensajeEstado->setText(
        tr("No hay conexión abierta con la base de datos local."));
    return;
  }

  QString sql = QStringLiteral(
      "SELECT cod, descripcion, nombre_online, pvp, precio_online, "
      "descuento_online, stock, stock_minimo_online, peso_gramos, "
      "disponible_online, destacado_online, permitir_sin_stock, "
      "solo_recogida_tienda, envio_frio "
      "FROM articulos WHERE 1=1");

  const bool soloWeb = ui->checkBoxSoloDisponiblesOnline->isChecked();
  if (soloWeb) {
    sql += QStringLiteral(" AND disponible_online = 1");
  }

  const QString filtro = ui->lineEditBuscarLocal->text().trimmed();
  if (!filtro.isEmpty()) {
    sql += QStringLiteral(
        " AND (cod LIKE :f OR descripcion LIKE :f OR nombre_online LIKE :f)");
  }
  sql += QStringLiteral(
      " ORDER BY COALESCE(NULLIF(nombre_online, ''), descripcion) ASC");

  QSqlQuery q(db);
  q.prepare(sql);
  if (!filtro.isEmpty()) {
    q.bindValue(QStringLiteral(":f"), QStringLiteral("%%1%").arg(filtro));
  }

  if (!q.exec()) {
    ui->labelResumenLocal->setText(tr("Error SQL"));
    ui->labelMensajeEstado->setText(
        tr("Error consultando artículos locales: %1").arg(q.lastError().text()));
    return;
  }

  ui->tableWidgetArticulosLocales->setSortingEnabled(false);
  ui->tableWidgetArticulosLocales->setRowCount(0);

  int row = 0;
  while (q.next()) {
    const QString cod = q.value(0).toString();
    const QString descTpv = q.value(1).toString().trimmed();
    const QString nombreOnline = q.value(2).toString().trimmed();
    const double pvp = q.value(3).toDouble();
    const bool tienePrecioOnline =
        !q.value(4).isNull() && q.value(4).toDouble() > 0.0;
    const double precioBase = tienePrecioOnline ? q.value(4).toDouble() : pvp;
    const double dto = q.value(5).toDouble();
    const double precioFinal = precioBase * (1.0 - (dto / 100.0));
    const int stockLocal = q.value(6).toInt();
    const int reserva = q.value(7).toInt();
    const int stockWebEst = qMax(0, stockLocal - reserva);
    const int pesoG = q.value(8).toInt();
    const bool dispOnline = q.value(9).toInt() != 0;
    const bool destacado = q.value(10).toInt() != 0;
    const bool sinStock = q.value(11).toInt() != 0;
    const bool soloRecogida = q.value(12).toInt() != 0;
    const bool frio = q.value(13).toInt() != 0;

    QStringList opciones;
    opciones << (dispOnline ? tr("Web") : tr("Local"));
    if (destacado)
      opciones << tr("Destacado");
    if (sinStock)
      opciones << tr("Encargo");
    if (soloRecogida)
      opciones << tr("Recogida");
    if (frio)
      opciones << tr("Frío");

    ui->tableWidgetArticulosLocales->insertRow(row);

    auto *itemBase = new QTableWidgetItem(QString::number(precioBase, 'f', 2));
    itemBase->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
    auto *itemDto = new QTableWidgetItem(QString::number(dto, 'f', 2));
    itemDto->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
    auto *itemFinal =
        new QTableWidgetItem(QString::number(precioFinal, 'f', 2));
    itemFinal->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
    auto *itemStock = new QTableWidgetItem(QString::number(stockLocal));
    itemStock->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
    auto *itemRes = new QTableWidgetItem(QString::number(reserva));
    itemRes->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
    auto *itemStockWeb = new QTableWidgetItem(QString::number(stockWebEst));
    itemStockWeb->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
    auto *itemPeso = new QTableWidgetItem(QString::number(pesoG));
    itemPeso->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);

    ui->tableWidgetArticulosLocales->setItem(row, 0, new QTableWidgetItem(cod));
    ui->tableWidgetArticulosLocales->setItem(
        row, 1,
        new QTableWidgetItem(nombreOnline.isEmpty() ? descTpv : nombreOnline));
    ui->tableWidgetArticulosLocales->setItem(row, 2, itemBase);
    ui->tableWidgetArticulosLocales->setItem(row, 3, itemDto);
    ui->tableWidgetArticulosLocales->setItem(row, 4, itemFinal);
    ui->tableWidgetArticulosLocales->setItem(row, 5, itemStock);
    ui->tableWidgetArticulosLocales->setItem(row, 6, itemRes);
    ui->tableWidgetArticulosLocales->setItem(row, 7, itemStockWeb);
    ui->tableWidgetArticulosLocales->setItem(row, 8, itemPeso);
    ui->tableWidgetArticulosLocales->setItem(
        row, 9, new QTableWidgetItem(opciones.join(QStringLiteral(", "))));
    ++row;
  }

  ui->tableWidgetArticulosLocales->resizeColumnsToContents();
  ui->tableWidgetArticulosLocales->horizontalHeader()->setSectionResizeMode(
      1, QHeaderView::Stretch);
  ui->tableWidgetArticulosLocales->setSortingEnabled(true);
  ui->labelResumenLocal->setText(tr("%1 artículo(s)").arg(row));
}

// ── Pestaña 3: Pedidos Online ──

void DialogWooCommerce::on_pushButtonRefrescarPedidos_clicked() {
  cargarPedidosWeb();
}

void DialogWooCommerce::cargarPedidosWeb() {
  const WooCommerceConfig cfg = m_wcClient->configuracion();
  if (!cfg.habilitado || !cfg.tieneCredenciales()) {
    ui->labelMensajeEstado->setText(
        tr("La integración con WooCommerce no está habilitada o faltan las claves API."));
    return;
  }

  const QString estado = ui->comboBoxEstadoPedido->currentData().toString();
  QString fechaDesdeIso;
  if (ui->checkBoxFiltrarFechaPedidos->isChecked()) {
    fechaDesdeIso =
        ui->dateEditPedidosDesde->date().toString(QStringLiteral("yyyy-MM-dd")) +
        QStringLiteral("T00:00:00");
  }

  ui->pushButtonRefrescarPedidos->setEnabled(false);
  ui->labelMensajeEstado->setText(tr("Consultando pedidos online..."));

  QPointer<DialogWooCommerce> self(this);
  m_wcClient->listarPedidos(
      estado, fechaDesdeIso, 1, 50,
      [self](const WooCommerceRespuesta &resp) {
        if (!self)
          return;
        self->ui->pushButtonRefrescarPedidos->setEnabled(true);

        if (!resp.ok) {
          self->ui->labelMensajeEstado->setText(
              tr("Error al cargar pedidos online: %1").arg(resp.error));
          return;
        }

        const QJsonArray arr = resp.json.array();
        self->ui->tableWidgetPedidosWeb->setRowCount(arr.size());

        for (int i = 0; i < arr.size(); ++i) {
          const QJsonObject o = arr.at(i).toObject();
          const QString num =
              o.value("number").toString(QString::number(o.value("id").toInt()));
          const QDateTime dt = QDateTime::fromString(
              o.value("date_created").toString(), Qt::ISODate);
          const QString fechaTxt =
              dt.isValid() ? dt.toString(QStringLiteral("yyyy-MM-dd HH:mm"))
                           : o.value("date_created").toString().left(16);

          const QJsonObject billing = o.value("billing").toObject();
          const QString cliente =
              (billing.value("first_name").toString() + QLatin1Char(' ') +
               billing.value("last_name").toString())
                  .trimmed();
          const QString clienteFinal =
              cliente.isEmpty() ? billing.value("email").toString() : cliente;

          const QString estadoTxt =
              traducirEstadoPedido(o.value("status").toString());
          const QJsonArray items = o.value("line_items").toArray();
          int totalUnidades = 0;
          for (const QJsonValue &iv : items) {
            totalUnidades += iv.toObject().value("quantity").toInt();
          }
          const QString totalStr = o.value("total").toString();
          const QString metodoPago = o.value("payment_method_title").toString();

          auto *itemNum = new QTableWidgetItem(QStringLiteral("#") + num);
          itemNum->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
          auto *itemArts = new QTableWidgetItem(QString::number(totalUnidades));
          itemArts->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
          auto *itemTotal = new QTableWidgetItem(totalStr);
          itemTotal->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);

          self->ui->tableWidgetPedidosWeb->setItem(i, 0, itemNum);
          self->ui->tableWidgetPedidosWeb->setItem(
              i, 1, new QTableWidgetItem(fechaTxt));
          self->ui->tableWidgetPedidosWeb->setItem(
              i, 2, new QTableWidgetItem(clienteFinal));
          self->ui->tableWidgetPedidosWeb->setItem(
              i, 3, new QTableWidgetItem(estadoTxt));
          self->ui->tableWidgetPedidosWeb->setItem(i, 4, itemArts);
          self->ui->tableWidgetPedidosWeb->setItem(i, 5, itemTotal);
          self->ui->tableWidgetPedidosWeb->setItem(
              i, 6, new QTableWidgetItem(metodoPago));
        }

        self->ui->tableWidgetPedidosWeb->resizeColumnsToContents();
        self->ui->tableWidgetPedidosWeb->horizontalHeader()
            ->setSectionResizeMode(2, QHeaderView::Stretch);

        const int totalTxt = (resp.totalItems >= 0) ? resp.totalItems : arr.size();
        self->ui->labelResumenPedidos->setText(tr("%1 pedido(s)").arg(totalTxt));
        self->ui->labelMensajeEstado->setText(
            tr("Pedidos online actualizados (%1 mostrado(s)).").arg(arr.size()));
      });
}

// ── Pestaña 4: Clientes (Web ↔ TPV) ──

QString DialogWooCommerce::normalizarTelefono(const QString &tel) {
  QString digitos = tel;
  digitos.remove(QRegularExpression(QStringLiteral("[^0-9]")));
  if (digitos.startsWith(QLatin1String("0034")) && digitos.length() > 11) {
    digitos = digitos.mid(4);
  } else if (digitos.startsWith(QLatin1String("34")) && digitos.length() > 9) {
    digitos = digitos.mid(2);
  }
  return digitos;
}

bool DialogWooCommerce::esEmailValido(const QString &email) {
  const QString e = email.trimmed();
  const int at = e.indexOf(QLatin1Char('@'));
  if (at <= 0 || e.contains(QLatin1Char(' ')))
    return false;
  const int dot = e.indexOf(QLatin1Char('.'), at + 2);
  return (dot > at + 1 && dot < e.length() - 1);
}

void DialogWooCommerce::on_pushButtonCompararClientes_clicked() {
  if (m_subidaEnCurso)
    return;
  compararClientesWebYLocal();
}

void DialogWooCommerce::compararClientesWebYLocal() {
  const WooCommerceConfig cfg = m_wcClient->configuracion();
  if (!cfg.habilitado || !cfg.tieneCredenciales()) {
    ui->labelMensajeEstado->setText(
        tr("Activa WooCommerce y configura las claves API antes de comparar clientes."));
    return;
  }

  if (!conf) {
    ui->labelMensajeEstado->setText(tr("Sin configuración local disponible."));
    return;
  }

  QSqlDatabase db = QSqlDatabase::database(conf->getConexionLocal());
  if (!db.isValid() || !db.isOpen()) {
    ui->labelMensajeEstado->setText(
        tr("No hay conexión abierta con la base de datos local."));
    return;
  }

  // 1. Leer clientes locales (excluyendo Cliente Contado idCliente <= 1)
  QVector<ClienteLocalRow> locales;
  QSqlQuery qLoc(db);
  if (!qLoc.exec("SELECT * FROM clientes WHERE idCliente > 1 ORDER BY idCliente ASC")) {
    ui->labelMensajeEstado->setText(
        tr("Error leyendo clientes locales: %1").arg(qLoc.lastError().text()));
    return;
  }
  while (qLoc.next()) {
    const QSqlRecord rec = qLoc.record();
    ClienteLocalRow r;
    r.idCliente = rec.value("idCliente").toInt();
    r.nombre = rec.value("nombre").toString().trimmed();
    r.apellidos = rec.value("apellidos").toString().trimmed();
    r.direccion = rec.value("direccion").toString().trimmed();
    r.cp = rec.value("cp").toString().trimmed();
    r.localidad = rec.value("localidad").toString().trimmed();
    r.provincia = rec.value("provincia").toString().trimmed();
    r.nif = rec.value("nif").toString().trimmed();
    r.telefono = rec.value("telefono").toString().trimmed();
    r.telefono2 = rec.value("telefono2").toString().trimmed();
    r.mail = rec.value("mail").toString().trimmed();
    r.descuento = rec.value("descuento").toDouble();
    const QDate fAlta = rec.value("fechaAlta").toDate();
    r.fechaAlta = fAlta.isValid()
                      ? fAlta.toString(QStringLiteral("yyyy-MM-dd"))
                      : rec.value("fechaAlta").toString().left(10);
    r.notas = rec.value("notas").toString();
    r.online = baseDatos::extraerDatosOnlineCliente(rec);
    locales.append(r);
  }

  ui->pushButtonCompararClientes->setEnabled(false);
  ui->pushButtonImportarClientes->setEnabled(false);
  ui->pushButtonSubirClientes->setEnabled(false);
  ui->labelMensajeEstado->setText(
      tr("Descargando clientes de WooCommerce para comparar con %1 clientes locales...")
          .arg(locales.size()));

  QPointer<DialogWooCommerce> self(this);
  m_wcClient->listarTodosLosClientes(
      [self, locales](bool ok, const QJsonArray &clientesWebJson,
                      const QString &error) {
        if (!self)
          return;
        self->ui->pushButtonCompararClientes->setEnabled(true);
        self->ui->pushButtonImportarClientes->setEnabled(true);
        self->ui->pushButtonSubirClientes->setEnabled(
            self->m_wcClient->configuracion().syncClientesBidireccional);

        if (!ok) {
          self->ui->labelMensajeEstado->setText(
              tr("Error descargando clientes de WooCommerce: %1").arg(error));
          return;
        }

        // 2. Parsear clientes web
        QVector<ClienteWebRow> webs;
        webs.reserve(clientesWebJson.size());
        for (const QJsonValue &v : clientesWebJson) {
          const QJsonObject o = v.toObject();
          const QJsonObject billing = o.value("billing").toObject();
          const QJsonObject shipping = o.value("shipping").toObject();
          ClienteWebRow w;
          w.wcId = o.value("id").toInt();
          w.firstName = o.value("first_name").toString().trimmed();
          if (w.firstName.isEmpty())
            w.firstName = billing.value("first_name").toString().trimmed();
          w.lastName = o.value("last_name").toString().trimmed();
          if (w.lastName.isEmpty())
            w.lastName = billing.value("last_name").toString().trimmed();
          w.email = o.value("email").toString().trimmed();
          if (w.email.isEmpty())
            w.email = billing.value("email").toString().trimmed();
          w.phone = billing.value("phone").toString().trimmed();
          w.address1 = billing.value("address_1").toString().trimmed();
          w.postcode = billing.value("postcode").toString().trimmed();
          w.city = billing.value("city").toString().trimmed();
          w.state = billing.value("state").toString().trimmed();
          w.country = billing.value("country").toString().trimmed().toUpper().left(2);
          w.nif = leerMeta(o, QStringLiteral("_billing_nif"));

          const QString shNombre =
              (shipping.value("first_name").toString() + QLatin1Char(' ') +
               shipping.value("last_name").toString())
                  .trimmed();
          const QString shDir = shipping.value("address_1").toString().trimmed();
          // Guardar shipping como dirección alternativa solo si difiere de billing o trae nombre propio
          const bool shippingDistinto =
              !shDir.isEmpty() &&
              (shDir.compare(w.address1, Qt::CaseInsensitive) != 0 ||
               shipping.value("postcode").toString().trimmed() != w.postcode);
          if (shippingDistinto) {
            w.envioNombre = shNombre;
            w.envioDireccion = shDir;
            w.envioCp = shipping.value("postcode").toString().trimmed();
            w.envioLocalidad = shipping.value("city").toString().trimmed();
            w.envioProvincia = shipping.value("state").toString().trimmed();
            w.envioPais =
                shipping.value("country").toString().trimmed().toUpper().left(2);
            w.envioTelefono = shipping.value("phone").toString().trimmed();
          }

          const QDateTime dt = QDateTime::fromString(
              o.value("date_created").toString(), Qt::ISODate);
          w.dateCreated =
              dt.isValid() ? dt.date().toString(QStringLiteral("yyyy-MM-dd"))
                           : QDate::currentDate().toString(QStringLiteral("yyyy-MM-dd"));
          webs.append(w);
        }

        // 3. Índices de búsqueda rápida sobre los locales
        QHash<int, int> localPorWcId;
        QHash<QString, int> localPorEmail;
        QHash<QString, int> localPorTel;
        for (int i = 0; i < locales.size(); ++i) {
          if (locales[i].online.wcCustomerId > 0) {
            localPorWcId.insert(locales[i].online.wcCustomerId, i);
          }
          const QString mailLow = locales[i].mail.trimmed().toLower();
          if (esEmailValido(mailLow) && !localPorEmail.contains(mailLow)) {
            localPorEmail.insert(mailLow, i);
          }
          const QString t1 = normalizarTelefono(locales[i].telefono);
          if (t1.length() >= 7 && !localPorTel.contains(t1)) {
            localPorTel.insert(t1, i);
          }
          const QString t2 = normalizarTelefono(locales[i].telefono2);
          if (t2.length() >= 7 && !localPorTel.contains(t2)) {
            localPorTel.insert(t2, i);
          }
        }

        // 4. Cruce: wc_customer_id → email → teléfono normalizado
        QSet<int> localesEmparejados;
        self->m_filasClientes.clear();

        for (const ClienteWebRow &w : webs) {
          int idxLoc = -1;
          QString metodoMatch;
          if (w.wcId > 0 && localPorWcId.contains(w.wcId)) {
            idxLoc = localPorWcId.value(w.wcId);
            metodoMatch = tr("ID WooCommerce");
          } else {
            const QString mailW = w.email.trimmed().toLower();
            if (esEmailValido(mailW) && localPorEmail.contains(mailW)) {
              const int cand = localPorEmail.value(mailW);
              if (!localesEmparejados.contains(cand)) {
                idxLoc = cand;
                metodoMatch = tr("Email");
              }
            }
          }
          if (idxLoc < 0) {
            const QString telW = normalizarTelefono(w.phone);
            if (telW.length() >= 7 && localPorTel.contains(telW)) {
              const int cand = localPorTel.value(telW);
              if (!localesEmparejados.contains(cand)) {
                idxLoc = cand;
                metodoMatch = tr("Teléfono");
              }
            }
          }

          FilaComparacionCliente fila;
          fila.tieneWeb = true;
          fila.web = w;

          if (idxLoc >= 0) {
            localesEmparejados.insert(idxLoc);
            const ClienteLocalRow &loc = locales[idxLoc];
            fila.tieneLocal = true;
            fila.local = loc;

            QStringList diffs;
            if (loc.online.wcCustomerId != w.wcId)
              diffs << tr("Sin enlazar WC ID");
            if (loc.nombre.compare(w.firstName, Qt::CaseInsensitive) != 0 &&
                !w.firstName.isEmpty())
              diffs << tr("Nombre");
            if (loc.apellidos.compare(w.lastName, Qt::CaseInsensitive) != 0 &&
                !w.lastName.isEmpty())
              diffs << tr("Apellidos");
            if (loc.mail.compare(w.email, Qt::CaseInsensitive) != 0 &&
                !w.email.isEmpty())
              diffs << tr("Email");
            const QString tLoc = normalizarTelefono(loc.telefono);
            const QString tWeb = normalizarTelefono(w.phone);
            if (!tWeb.isEmpty() && tLoc != tWeb)
              diffs << tr("Teléfono");
            if (!w.address1.isEmpty() &&
                loc.direccion.compare(w.address1, Qt::CaseInsensitive) != 0)
              diffs << tr("Dirección");
            if (!w.postcode.isEmpty() && loc.cp != w.postcode)
              diffs << tr("CP");
            if (!w.city.isEmpty() &&
                loc.localidad.compare(w.city, Qt::CaseInsensitive) != 0)
              diffs << tr("Localidad");
            if (!w.state.isEmpty() &&
                loc.provincia.compare(w.state, Qt::CaseInsensitive) != 0)
              diffs << tr("Provincia");
            if (!w.country.isEmpty() &&
                loc.online.pais.compare(w.country, Qt::CaseInsensitive) != 0)
              diffs << tr("País");
            if (!w.envioDireccion.isEmpty() &&
                loc.online.envioDireccion.compare(w.envioDireccion,
                                                  Qt::CaseInsensitive) != 0)
              diffs << tr("Envío");

            if (diffs.isEmpty()) {
              fila.estado = EstadoSyncCliente::EnlazadoAlDia;
              fila.detalle = tr("Enlazado (%1)").arg(metodoMatch);
            } else {
              fila.estado = EstadoSyncCliente::CoincideSinEnlazarODiferencias;
              fila.detalle = tr("%1 · Cambios: %2")
                                 .arg(metodoMatch, diffs.join(QStringLiteral(", ")));
            }
          } else {
            fila.estado = EstadoSyncCliente::NuevoEnWeb;
            fila.detalle = tr("No existe en TPV (se creará con dto. 0%)");
          }
          self->m_filasClientes.append(fila);
        }

        // 5. Añadir los clientes locales que no tienen pareja en la web
        for (int i = 0; i < locales.size(); ++i) {
          if (localesEmparejados.contains(i))
            continue;
          FilaComparacionCliente fila;
          fila.tieneLocal = true;
          fila.local = locales[i];
          if (esEmailValido(locales[i].mail)) {
            fila.estado = EstadoSyncCliente::SoloEnTpvConEmail;
            fila.detalle = tr("Listo para subir a WooCommerce");
          } else {
            fila.estado = EstadoSyncCliente::SinEmail;
            fila.detalle = tr("Sin email válido (no subible a WooCommerce)");
          }
          self->m_filasClientes.append(fila);
        }

        self->pintarTablaClientesSync();
        self->ui->labelMensajeEstado->setText(
            tr("Comparación completada: %1 cliente(s) web y %2 local(es).")
                .arg(webs.size())
                .arg(locales.size()));
      });
}

void DialogWooCommerce::pintarTablaClientesSync() {
  const QString filtroTexto =
      ui->lineEditBuscarClientesSync->text().trimmed().toLower();
  const QString filtroEstado =
      ui->comboBoxFiltroClientesSync->currentData().toString();

  int nNuevosWeb = 0, nSoloTpv = 0, nDiff = 0, nOk = 0, nSinEmail = 0;
  for (const auto &f : m_filasClientes) {
    switch (f.estado) {
    case EstadoSyncCliente::NuevoEnWeb:
      ++nNuevosWeb;
      break;
    case EstadoSyncCliente::SoloEnTpvConEmail:
      ++nSoloTpv;
      break;
    case EstadoSyncCliente::CoincideSinEnlazarODiferencias:
      ++nDiff;
      break;
    case EstadoSyncCliente::EnlazadoAlDia:
      ++nOk;
      break;
    case EstadoSyncCliente::SinEmail:
      ++nSinEmail;
      break;
    }
  }
  ui->labelResumenClientesSync->setText(
      tr("Web: %1 | TPV: %2 | Diff: %3 | OK: %4 | Sin mail: %5")
          .arg(nNuevosWeb)
          .arg(nSoloTpv)
          .arg(nDiff)
          .arg(nOk)
          .arg(nSinEmail));

  m_pintandoTablaClientes = true;
  ui->tableWidgetClientesSync->setRowCount(0);

  int row = 0;
  for (int i = 0; i < m_filasClientes.size(); ++i) {
    const FilaComparacionCliente &f = m_filasClientes[i];

    // Filtro por estado
    if (filtroEstado == QLatin1String("pendientes") &&
        (f.estado == EstadoSyncCliente::EnlazadoAlDia ||
         f.estado == EstadoSyncCliente::SinEmail)) {
      continue;
    }
    if (filtroEstado == QLatin1String("nuevo_web") &&
        f.estado != EstadoSyncCliente::NuevoEnWeb) {
      continue;
    }
    if (filtroEstado == QLatin1String("solo_tpv") &&
        f.estado != EstadoSyncCliente::SoloEnTpvConEmail) {
      continue;
    }
    if (filtroEstado == QLatin1String("diferencias") &&
        f.estado != EstadoSyncCliente::CoincideSinEnlazarODiferencias) {
      continue;
    }
    if (filtroEstado == QLatin1String("enlazado") &&
        f.estado != EstadoSyncCliente::EnlazadoAlDia) {
      continue;
    }
    if (filtroEstado == QLatin1String("sin_email") &&
        f.estado != EstadoSyncCliente::SinEmail) {
      continue;
    }

    const QString nombreCompleto =
        f.tieneLocal
            ? (f.local.nombre + QLatin1Char(' ') + f.local.apellidos).trimmed()
            : (f.web.firstName + QLatin1Char(' ') + f.web.lastName).trimmed();
    const QString email = f.tieneLocal && !f.local.mail.isEmpty()
                              ? f.local.mail
                              : f.web.email;
    const QString tel = f.tieneLocal && !f.local.telefono.isEmpty()
                            ? f.local.telefono
                            : f.web.phone;
    const QString idTpvTxt =
        f.tieneLocal ? QString::number(f.local.idCliente) : QStringLiteral("-");
    const QString wcIdTxt =
        f.tieneWeb ? QString::number(f.web.wcId) : QStringLiteral("-");
    const QString dtoTxt =
        f.tieneLocal ? QString::number(f.local.descuento, 'f', 2)
                     : QStringLiteral("0.00");

    // Filtro de texto
    if (!filtroTexto.isEmpty()) {
      const QString haystack =
          (nombreCompleto + QLatin1Char(' ') + email + QLatin1Char(' ') + tel +
           QLatin1Char(' ') + idTpvTxt + QLatin1Char(' ') + wcIdTxt +
           QLatin1Char(' ') + f.detalle)
              .toLower();
      if (!haystack.contains(filtroTexto))
        continue;
    }

    ui->tableWidgetClientesSync->insertRow(row);

    auto *itemEstado = new QTableWidgetItem(textoEstadoSyncCliente(f.estado));
    itemEstado->setData(Qt::UserRole, i);
    if (f.estado != EstadoSyncCliente::SinEmail) {
      itemEstado->setFlags(itemEstado->flags() | Qt::ItemIsUserCheckable);
      itemEstado->setCheckState(f.seleccionado ? Qt::Checked : Qt::Unchecked);
    }

    // Colores suaves coherentes con la paleta GreenLeaf
    QColor bgColor;
    switch (f.estado) {
    case EstadoSyncCliente::NuevoEnWeb:
      bgColor = QColor("#e3f2fd");
      break;
    case EstadoSyncCliente::SoloEnTpvConEmail:
      bgColor = QColor("#e8f5e9");
      break;
    case EstadoSyncCliente::CoincideSinEnlazarODiferencias:
      bgColor = QColor("#fff8e1");
      break;
    case EstadoSyncCliente::EnlazadoAlDia:
      bgColor = QColor("#ffffff");
      break;
    case EstadoSyncCliente::SinEmail:
      bgColor = QColor("#f5f5f5");
      break;
    }
    itemEstado->setBackground(bgColor);

    auto *itemIdTpv = new QTableWidgetItem(idTpvTxt);
    itemIdTpv->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
    auto *itemWcId = new QTableWidgetItem(wcIdTxt);
    itemWcId->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
    auto *itemDto = new QTableWidgetItem(dtoTxt);
    itemDto->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);

    ui->tableWidgetClientesSync->setItem(row, 0, itemEstado);
    ui->tableWidgetClientesSync->setItem(row, 1, itemIdTpv);
    ui->tableWidgetClientesSync->setItem(row, 2, itemWcId);
    ui->tableWidgetClientesSync->setItem(
        row, 3, new QTableWidgetItem(nombreCompleto));
    ui->tableWidgetClientesSync->setItem(row, 4, new QTableWidgetItem(email));
    ui->tableWidgetClientesSync->setItem(row, 5, new QTableWidgetItem(tel));
    ui->tableWidgetClientesSync->setItem(row, 6, itemDto);
    ui->tableWidgetClientesSync->setItem(
        row, 7, new QTableWidgetItem(f.detalle));
    ++row;
  }

  ui->tableWidgetClientesSync->resizeColumnsToContents();
  ui->tableWidgetClientesSync->horizontalHeader()->setSectionResizeMode(
      7, QHeaderView::Stretch);
  m_pintandoTablaClientes = false;
}

void DialogWooCommerce::sincronizarSeleccionDesdeTabla() {
  for (int r = 0; r < ui->tableWidgetClientesSync->rowCount(); ++r) {
    QTableWidgetItem *item = ui->tableWidgetClientesSync->item(r, 0);
    if (!item || !(item->flags() & Qt::ItemIsUserCheckable))
      continue;
    const int idx = item->data(Qt::UserRole).toInt();
    if (idx >= 0 && idx < m_filasClientes.size()) {
      m_filasClientes[idx].seleccionado = (item->checkState() == Qt::Checked);
    }
  }
}

void DialogWooCommerce::on_pushButtonMarcarWebATpv_clicked() {
  for (auto &f : m_filasClientes) {
    f.seleccionado =
        (f.estado == EstadoSyncCliente::NuevoEnWeb ||
         f.estado == EstadoSyncCliente::CoincideSinEnlazarODiferencias);
  }
  pintarTablaClientesSync();
}

void DialogWooCommerce::on_pushButtonMarcarTpvAWeb_clicked() {
  for (auto &f : m_filasClientes) {
    f.seleccionado =
        (f.estado == EstadoSyncCliente::SoloEnTpvConEmail ||
         f.estado == EstadoSyncCliente::CoincideSinEnlazarODiferencias);
  }
  pintarTablaClientesSync();
}

void DialogWooCommerce::on_pushButtonDesmarcarClientes_clicked() {
  for (auto &f : m_filasClientes) {
    f.seleccionado = false;
  }
  pintarTablaClientesSync();
}

void DialogWooCommerce::on_pushButtonImportarClientes_clicked() {
  if (m_subidaEnCurso)
    return;
  sincronizarSeleccionDesdeTabla();

  int nNuevos = 0, nActualizar = 0;
  QVector<int> indices;
  for (int i = 0; i < m_filasClientes.size(); ++i) {
    const auto &f = m_filasClientes[i];
    if (!f.seleccionado || !f.tieneWeb)
      continue;
    if (f.estado == EstadoSyncCliente::NuevoEnWeb) {
      ++nNuevos;
      indices.append(i);
    } else if (f.estado == EstadoSyncCliente::CoincideSinEnlazarODiferencias) {
      ++nActualizar;
      indices.append(i);
    }
  }

  if (indices.isEmpty()) {
    QMessageBox::information(
        this, tr("Sin selección"),
        tr("Marca al menos un cliente 'Nuevo en Web' o 'Con diferencias' para importar o enlazar."));
    return;
  }

  const WooCommerceConfig cfg = m_wcClient->configuracion();
  const QString avisoDesc =
      cfg.conservarDescuentoLocal
          ? tr("\nSe conservarán el descuento y las notas locales de los clientes existentes.")
          : tr("\nSe actualizará el cliente existente desde los datos de la web.");

  if (QMessageBox::question(
          this, tr("Confirmar importación Web → TPV"),
          tr("Se crearán %1 cliente(s) nuevo(s) y se enlazarán/actualizarán %2 cliente(s) existente(s) en la base de datos local.%3\n\n¿Deseas continuar?")
              .arg(nNuevos)
              .arg(nActualizar)
              .arg(avisoDesc),
          QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes) {
    return;
  }

  QSqlDatabase db = QSqlDatabase::database(conf->getConexionLocal());
  if (!db.isValid() || !db.isOpen()) {
    QMessageBox::warning(this, tr("Error"),
                         tr("La base de datos local no está disponible."));
    return;
  }

  int creados = 0, actualizados = 0, errores = 0;
  QStringList detalleErrores;

  for (int idx : indices) {
    const FilaComparacionCliente &f = m_filasClientes[idx];
    const ClienteWebRow &w = f.web;
    const QString paisFinal = w.country.isEmpty() ? cfg.paisDefecto : w.country;

    if (!f.tieneLocal) {
      QSqlQuery qIns(db);
      qIns.prepare(
          "INSERT INTO clientes (nombre, apellidos, direccion, cp, localidad, "
          "provincia, nif, telefono, telefono2, mail, descuento, fechaAlta, "
          "notas, id_tienda_origen, pais, origen_web, envio_nombre, "
          "envio_direccion, envio_cp, envio_localidad, envio_provincia, "
          "envio_pais, envio_telefono, wc_customer_id) "
          "VALUES (?,?,?,?,?,?,?,?,?,?,0.00,?,?,0,?,1,?,?,?,?,?,?,?,?)");
      qIns.bindValue(0, recortar(w.firstName, 60));
      qIns.bindValue(1, recortar(w.lastName, 100));
      qIns.bindValue(2, nullableRecortado(w.address1, 150));
      qIns.bindValue(3, nullableRecortado(w.postcode, 10));
      qIns.bindValue(4, nullableRecortado(w.city, 60));
      qIns.bindValue(5, nullableRecortado(w.state, 60));
      qIns.bindValue(6, nullableRecortado(w.nif, 20));
      qIns.bindValue(7, recortar(w.phone, 25));
      qIns.bindValue(8, QStringLiteral(""));
      qIns.bindValue(9, nullableRecortado(w.email, 100));
      qIns.bindValue(10, w.dateCreated.isEmpty()
                             ? QDate::currentDate().toString(QStringLiteral("yyyy-MM-dd"))
                             : w.dateCreated);
      qIns.bindValue(11, QStringLiteral(""));
      qIns.bindValue(12, recortar(paisFinal, 2).toUpper());
      qIns.bindValue(13, nullableRecortado(w.envioNombre, 100));
      qIns.bindValue(14, nullableRecortado(w.envioDireccion, 150));
      qIns.bindValue(15, nullableRecortado(w.envioCp, 10));
      qIns.bindValue(16, nullableRecortado(w.envioLocalidad, 60));
      qIns.bindValue(17, nullableRecortado(w.envioProvincia, 60));
      qIns.bindValue(18, nullableRecortado(w.envioPais.toUpper(), 2));
      qIns.bindValue(19, nullableRecortado(w.envioTelefono, 25));
      qIns.bindValue(20, w.wcId);

      if (qIns.exec()) {
        ++creados;
      } else {
        ++errores;
        detalleErrores << tr("WC #%1: %2").arg(w.wcId).arg(qIns.lastError().text());
      }
    } else {
      const ClienteLocalRow &loc = f.local;
      auto preferirWeb = [](const QString &webVal, const QString &locVal) {
        return webVal.trimmed().isEmpty() ? locVal : webVal.trimmed();
      };

      QSqlQuery qUpd(db);
      qUpd.prepare(
          "UPDATE clientes SET "
          "nombre = ?, apellidos = ?, direccion = ?, cp = ?, localidad = ?, "
          "provincia = ?, nif = ?, telefono = ?, mail = ?, pais = ?, "
          "origen_web = 1, envio_nombre = ?, envio_direccion = ?, envio_cp = ?, "
          "envio_localidad = ?, envio_provincia = ?, envio_pais = ?, "
          "envio_telefono = ?, wc_customer_id = ? "
          "WHERE idCliente = ?");
      qUpd.bindValue(0, recortar(preferirWeb(w.firstName, loc.nombre), 60));
      qUpd.bindValue(1, recortar(preferirWeb(w.lastName, loc.apellidos), 100));
      qUpd.bindValue(2, nullableRecortado(preferirWeb(w.address1, loc.direccion), 150));
      qUpd.bindValue(3, nullableRecortado(preferirWeb(w.postcode, loc.cp), 10));
      qUpd.bindValue(4, nullableRecortado(preferirWeb(w.city, loc.localidad), 60));
      qUpd.bindValue(5, nullableRecortado(preferirWeb(w.state, loc.provincia), 60));
      qUpd.bindValue(6, nullableRecortado(preferirWeb(w.nif, loc.nif), 20));
      qUpd.bindValue(7, recortar(preferirWeb(w.phone, loc.telefono), 25));
      qUpd.bindValue(8, nullableRecortado(preferirWeb(w.email, loc.mail), 100));
      qUpd.bindValue(9, recortar(preferirWeb(w.country, loc.online.pais), 2).toUpper());
      qUpd.bindValue(10, nullableRecortado(preferirWeb(w.envioNombre, loc.online.envioNombre), 100));
      qUpd.bindValue(11, nullableRecortado(preferirWeb(w.envioDireccion, loc.online.envioDireccion), 150));
      qUpd.bindValue(12, nullableRecortado(preferirWeb(w.envioCp, loc.online.envioCp), 10));
      qUpd.bindValue(13, nullableRecortado(preferirWeb(w.envioLocalidad, loc.online.envioLocalidad), 60));
      qUpd.bindValue(14, nullableRecortado(preferirWeb(w.envioProvincia, loc.online.envioProvincia), 60));
      qUpd.bindValue(15, nullableRecortado(preferirWeb(w.envioPais, loc.online.envioPais).toUpper(), 2));
      qUpd.bindValue(16, nullableRecortado(preferirWeb(w.envioTelefono, loc.online.envioTelefono), 25));
      qUpd.bindValue(17, w.wcId);
      qUpd.bindValue(18, loc.idCliente);

      if (qUpd.exec()) {
        ++actualizados;
      } else {
        ++errores;
        detalleErrores << tr("TPV #%1: %2")
                              .arg(loc.idCliente)
                              .arg(qUpd.lastError().text());
      }
    }
  }

  QString resumen = tr("Importación finalizada.\nCreados: %1\nActualizados/enlazados: %2\nErrores: %3")
                        .arg(creados)
                        .arg(actualizados)
                        .arg(errores);
  if (!detalleErrores.isEmpty()) {
    resumen += tr("\n\nDetalles:\n") + detalleErrores.mid(0, 10).join(QLatin1Char('\n'));
  }
  QMessageBox::information(this, tr("Importación Web → TPV"), resumen);
  compararClientesWebYLocal();
}

QJsonObject DialogWooCommerce::construirPayloadClienteWeb(
    const ClienteLocalRow &loc, const WooCommerceConfig &cfg) const {
  QJsonObject obj;
  obj[QStringLiteral("email")] = loc.mail.trimmed();
  obj[QStringLiteral("first_name")] = loc.nombre.trimmed();
  obj[QStringLiteral("last_name")] = loc.apellidos.trimmed();

  const QString paisBilling = loc.online.pais.trimmed().isEmpty()
                                  ? cfg.paisDefecto
                                  : loc.online.pais.trimmed().toUpper().left(2);
  QJsonObject billing;
  billing[QStringLiteral("first_name")] = loc.nombre.trimmed();
  billing[QStringLiteral("last_name")] = loc.apellidos.trimmed();
  billing[QStringLiteral("address_1")] = loc.direccion.trimmed();
  billing[QStringLiteral("city")] = loc.localidad.trimmed();
  billing[QStringLiteral("state")] = loc.provincia.trimmed();
  billing[QStringLiteral("postcode")] = loc.cp.trimmed();
  billing[QStringLiteral("country")] = paisBilling;
  billing[QStringLiteral("email")] = loc.mail.trimmed();
  billing[QStringLiteral("phone")] = loc.telefono.trimmed();
  obj[QStringLiteral("billing")] = billing;

  // Shipping: usar dirección alternativa si existe; si no, copiar billing
  QJsonObject shipping;
  if (!loc.online.envioDireccion.trimmed().isEmpty()) {
    const QStringList partes =
        loc.online.envioNombre.trimmed().split(QLatin1Char(' '), Qt::SkipEmptyParts);
    const QString shFirst = partes.isEmpty() ? loc.nombre.trimmed() : partes.first();
    const QString shLast = partes.size() > 1 ? partes.mid(1).join(QLatin1Char(' ')) : QString();
    shipping[QStringLiteral("first_name")] = shFirst;
    shipping[QStringLiteral("last_name")] = shLast;
    shipping[QStringLiteral("address_1")] = loc.online.envioDireccion.trimmed();
    shipping[QStringLiteral("city")] = loc.online.envioLocalidad.trimmed();
    shipping[QStringLiteral("state")] = loc.online.envioProvincia.trimmed();
    shipping[QStringLiteral("postcode")] = loc.online.envioCp.trimmed();
    shipping[QStringLiteral("country")] =
        loc.online.envioPais.trimmed().isEmpty()
            ? paisBilling
            : loc.online.envioPais.trimmed().toUpper().left(2);
    shipping[QStringLiteral("phone")] =
        loc.online.envioTelefono.trimmed().isEmpty()
            ? loc.telefono.trimmed()
            : loc.online.envioTelefono.trimmed();
  } else {
    shipping[QStringLiteral("first_name")] = loc.nombre.trimmed();
    shipping[QStringLiteral("last_name")] = loc.apellidos.trimmed();
    shipping[QStringLiteral("address_1")] = loc.direccion.trimmed();
    shipping[QStringLiteral("city")] = loc.localidad.trimmed();
    shipping[QStringLiteral("state")] = loc.provincia.trimmed();
    shipping[QStringLiteral("postcode")] = loc.cp.trimmed();
    shipping[QStringLiteral("country")] = paisBilling;
    shipping[QStringLiteral("phone")] = loc.telefono.trimmed();
  }
  obj[QStringLiteral("shipping")] = shipping;

  if (cfg.guardarMetaClientes) {
    QJsonArray meta;
    QJsonObject mId;
    mId[QStringLiteral("key")] = QStringLiteral("tpv_id_cliente");
    mId[QStringLiteral("value")] = QString::number(loc.idCliente);
    meta.append(mId);

    QJsonObject mNif;
    mNif[QStringLiteral("key")] = QStringLiteral("_billing_nif");
    mNif[QStringLiteral("value")] = loc.nif.trimmed();
    meta.append(mNif);

    QJsonObject mDto;
    mDto[QStringLiteral("key")] = QStringLiteral("tpv_descuento");
    mDto[QStringLiteral("value")] = QString::number(loc.descuento, 'f', 2);
    meta.append(mDto);

    obj[QStringLiteral("meta_data")] = meta;
  }

  return obj;
}

void DialogWooCommerce::on_pushButtonSubirClientes_clicked() {
  if (m_subidaEnCurso)
    return;

  const WooCommerceConfig cfg = m_wcClient->configuracion();
  if (!cfg.syncClientesBidireccional) {
    QMessageBox::information(
        this, tr("Desactivado"),
        tr("La sincronización bidireccional de clientes está desactivada en Configuración → WooCommerce."));
    return;
  }

  sincronizarSeleccionDesdeTabla();

  int nCrear = 0, nActualizar = 0;
  m_colaSubidaIndices.clear();
  for (int i = 0; i < m_filasClientes.size(); ++i) {
    const auto &f = m_filasClientes[i];
    if (!f.seleccionado || !f.tieneLocal || !esEmailValido(f.local.mail))
      continue;
    if (f.estado == EstadoSyncCliente::SoloEnTpvConEmail) {
      ++nCrear;
      m_colaSubidaIndices.append(i);
    } else if (f.estado == EstadoSyncCliente::CoincideSinEnlazarODiferencias) {
      ++nActualizar;
      m_colaSubidaIndices.append(i);
    }
  }

  if (m_colaSubidaIndices.isEmpty()) {
    QMessageBox::information(
        this, tr("Sin selección"),
        tr("Marca al menos un cliente con email válido ('Solo en TPV' o 'Con diferencias') para subir o actualizar en WooCommerce."));
    return;
  }

  if (QMessageBox::question(
          this, tr("Confirmar subida TPV → Web"),
          tr("Se crearán %1 cliente(s) nuevo(s) y se actualizarán %2 cliente(s) en WooCommerce.\n\n"
             "Aviso: al crear cuentas nuevas por API, WooCommerce puede enviar un correo de bienvenida "
             "si esa notificación está activa en los ajustes de emails de WooCommerce.\n\n"
             "¿Deseas continuar?")
              .arg(nCrear)
              .arg(nActualizar),
          QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes) {
    return;
  }

  m_subidaCreados = 0;
  m_subidaActualizados = 0;
  m_subidaErrores = 0;
  m_subidaMensajesError.clear();
  m_subidaEnCurso = true;

  ui->pushButtonCompararClientes->setEnabled(false);
  ui->pushButtonImportarClientes->setEnabled(false);
  ui->pushButtonSubirClientes->setEnabled(false);

  procesarSiguienteSubidaCliente(0);
}

void DialogWooCommerce::procesarSiguienteSubidaCliente(int pos) {
  if (pos >= m_colaSubidaIndices.size()) {
    m_subidaEnCurso = false;
    ui->pushButtonCompararClientes->setEnabled(true);
    ui->pushButtonImportarClientes->setEnabled(true);
    ui->pushButtonSubirClientes->setEnabled(
        m_wcClient->configuracion().syncClientesBidireccional);

    QString resumen = tr("Subida finalizada.\nCreados en web: %1\nActualizados en web: %2\nErrores: %3")
                          .arg(m_subidaCreados)
                          .arg(m_subidaActualizados)
                          .arg(m_subidaErrores);
    if (!m_subidaMensajesError.isEmpty()) {
      resumen += tr("\n\nDetalles:\n") +
                 m_subidaMensajesError.mid(0, 10).join(QLatin1Char('\n'));
    }
    QMessageBox::information(this, tr("Subida TPV → Web"), resumen);
    compararClientesWebYLocal();
    return;
  }

  const int idx = m_colaSubidaIndices.at(pos);
  const FilaComparacionCliente fila = m_filasClientes.at(idx);
  const WooCommerceConfig cfg = m_wcClient->configuracion();
  const QJsonObject payload = construirPayloadClienteWeb(fila.local, cfg);

  ui->labelMensajeEstado->setText(
      tr("Subiendo cliente %1 de %2: %3...")
          .arg(pos + 1)
          .arg(m_colaSubidaIndices.size())
          .arg(fila.local.mail));

  QPointer<DialogWooCommerce> self(this);
  auto alTerminar = [self, pos, fila](const WooCommerceRespuesta &resp) {
    if (!self)
      return;
    if (!resp.ok) {
      ++self->m_subidaErrores;
      self->m_subidaMensajesError
          << tr("TPV #%1 (%2): %3")
                 .arg(fila.local.idCliente)
                 .arg(fila.local.mail, resp.error);
    } else {
      const int wcIdResp = resp.json.object().value(QLatin1String("id")).toInt();
      if (fila.tieneWeb) {
        ++self->m_subidaActualizados;
      } else {
        ++self->m_subidaCreados;
      }
      if (wcIdResp > 0 && conf) {
        QSqlDatabase db = QSqlDatabase::database(conf->getConexionLocal());
        if (db.isValid() && db.isOpen()) {
          QSqlQuery qLink(db);
          qLink.prepare("UPDATE clientes SET wc_customer_id = ? WHERE idCliente = ?");
          qLink.addBindValue(wcIdResp);
          qLink.addBindValue(fila.local.idCliente);
          qLink.exec();
        }
      }
    }
    self->procesarSiguienteSubidaCliente(pos + 1);
  };

  if (fila.tieneWeb && fila.web.wcId > 0) {
    m_wcClient->actualizarCliente(fila.web.wcId, payload, alTerminar);
  } else {
    m_wcClient->crearCliente(payload, alTerminar);
  }
}

void DialogWooCommerce::on_pushButtonCerrar_clicked() {
  accept();
}

QString DialogWooCommerce::traducirEstadoPedido(const QString &estado) {
  if (estado == QLatin1String("pending"))
    return tr("Pendiente");
  if (estado == QLatin1String("processing"))
    return tr("Procesando");
  if (estado == QLatin1String("on-hold"))
    return tr("En espera");
  if (estado == QLatin1String("completed"))
    return tr("Completado");
  if (estado == QLatin1String("cancelled"))
    return tr("Cancelado");
  if (estado == QLatin1String("refunded"))
    return tr("Reembolsado");
  if (estado == QLatin1String("failed"))
    return tr("Fallido");
  return estado;
}

QString DialogWooCommerce::traducirEstadoProducto(const QString &estado) {
  if (estado == QLatin1String("publish"))
    return tr("Publicado");
  if (estado == QLatin1String("draft"))
    return tr("Borrador");
  if (estado == QLatin1String("pending"))
    return tr("Pendiente");
  if (estado == QLatin1String("private"))
    return tr("Privado");
  return estado;
}

QString DialogWooCommerce::textoEstadoSyncCliente(EstadoSyncCliente estado) {
  switch (estado) {
  case EstadoSyncCliente::EnlazadoAlDia:
    return tr("Enlazado OK");
  case EstadoSyncCliente::NuevoEnWeb:
    return tr("Nuevo en Web");
  case EstadoSyncCliente::SoloEnTpvConEmail:
    return tr("Solo en TPV");
  case EstadoSyncCliente::CoincideSinEnlazarODiferencias:
    return tr("Diferencias");
  case EstadoSyncCliente::SinEmail:
    return tr("Sin email");
  }
  return QString();
}

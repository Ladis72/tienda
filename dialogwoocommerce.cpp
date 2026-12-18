#include "dialogwoocommerce.h"
#include "ui_dialogwoocommerce.h"
#include "configuracion.h"
#include "configuracionotros.h"

#include <QDate>
#include <QDateTime>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonObject>
#include <QPointer>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QTableWidgetItem>
#include <QtGlobal>

extern Configuracion *conf;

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

  // Solo administradores pueden abrir la pestaña de configuración de credenciales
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

/**
 * @brief Define columnas y políticas de redimensionado para las tres tablas del panel.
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
}

/**
 * @brief Recarga la configuración desde tienda.ini y opcionalmente comprueba la conexión en vivo.
 */
void DialogWooCommerce::recargarConfiguracion(bool probarEnVivo) {
  const WooCommerceConfig cfg = WooCommerceClient::cargarConfiguracion();
  m_wcClient->setConfiguracion(cfg);

  const QString urlTxt =
      cfg.urlTienda.isEmpty() ? tr("(sin URL)") : cfg.urlTienda;

  if (!cfg.habilitado) {
    ui->labelEstadoConexion->setText(
        tr("Integración desactivada · %1").arg(urlTxt));
    ui->labelMensajeEstado->setText(
        tr("Activa la integración y añade las claves API en 'Configurar...' para consultar WooCommerce."));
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
    ui->labelEstadoConexion->setText(tr("Faltan credenciales API para probar la conexión."));
    ui->labelMensajeEstado->setText(tr("Pulsa 'Configurar...' para introducir URL, Consumer Key y Consumer Secret."));
    return;
  }

  ui->pushButtonProbarConexion->setEnabled(false);
  ui->labelEstadoConexion->setText(tr("Comprobando conexión con %1...").arg(cfg.urlTienda));

  QPointer<DialogWooCommerce> self(this);
  m_wcClient->probarConexion([self, cfg](const WooCommerceRespuesta &resp) {
    if (!self)
      return;
    self->ui->pushButtonProbarConexion->setEnabled(true);
    if (resp.ok) {
      QString texto = tr("✅ Conectado a %1 (%2)").arg(cfg.urlTienda, resp.rutaApiUsada);
      if (resp.totalItems >= 0) {
        texto += tr(" · %1 producto(s) en catálogo web").arg(resp.totalItems);
      }
      self->ui->labelEstadoConexion->setText(texto);
      self->ui->labelMensajeEstado->setText(tr("Conexión verificada correctamente (modo solo lectura)."));
    } else {
      self->ui->labelEstadoConexion->setText(tr("❌ Error de conexión con %1").arg(cfg.urlTienda));
      self->ui->labelMensajeEstado->setText(resp.error);
    }
  });
}

void DialogWooCommerce::on_pushButtonConfigurar_clicked() {
  ConfiguracionOtros dlg(this);
  dlg.seleccionarPestanaWooCommerce();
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
  ui->labelMensajeEstado->setText(tr("Consultando catálogo web (página %1)...").arg(pagina));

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
          auto *itemPrecio = new QTableWidgetItem(precio.isEmpty() ? QStringLiteral("-") : precio);
          itemPrecio->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
          auto *itemOferta = new QTableWidgetItem(oferta.isEmpty() ? QStringLiteral("-") : oferta);
          itemOferta->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
          auto *itemStock = new QTableWidgetItem(stockTxt);
          itemStock->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);

          self->ui->tableWidgetProductosWeb->setItem(i, 0, itemId);
          self->ui->tableWidgetProductosWeb->setItem(i, 1, new QTableWidgetItem(sku));
          self->ui->tableWidgetProductosWeb->setItem(i, 2, new QTableWidgetItem(nombre));
          self->ui->tableWidgetProductosWeb->setItem(i, 3, itemPrecio);
          self->ui->tableWidgetProductosWeb->setItem(i, 4, itemOferta);
          self->ui->tableWidgetProductosWeb->setItem(i, 5, itemStock);
          self->ui->tableWidgetProductosWeb->setItem(i, 6, new QTableWidgetItem(estado));
        }

        self->ui->tableWidgetProductosWeb->resizeColumnsToContents();
        self->ui->tableWidgetProductosWeb->horizontalHeader()->setSectionResizeMode(
            2, QHeaderView::Stretch);

        const int totalTxt = (resp.totalItems >= 0) ? resp.totalItems : arr.size();
        self->ui->labelResumenWeb->setText(tr("%1 producto(s)").arg(totalTxt));
        self->ui->labelPaginaWeb->setText(
            tr("Página %1 / %2").arg(self->m_paginaWebActual).arg(self->m_totalPaginasWeb));
        self->ui->pushButtonPrevWeb->setEnabled(self->m_paginaWebActual > 1);
        self->ui->pushButtonNextWeb->setEnabled(
            self->m_paginaWebActual < self->m_totalPaginasWeb);
        self->ui->labelMensajeEstado->setText(
            tr("Catálogo web actualizado (%1 fila(s) en esta página).").arg(arr.size()));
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
    ui->labelMensajeEstado->setText(tr("No hay conexión abierta con la base de datos local."));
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
  sql += QStringLiteral(" ORDER BY COALESCE(NULLIF(nombre_online, ''), descripcion) ASC");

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
    const bool tienePrecioOnline = !q.value(4).isNull() && q.value(4).toDouble() > 0.0;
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
    if (dispOnline)
      opciones << tr("Web");
    else
      opciones << tr("Local");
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
    auto *itemFinal = new QTableWidgetItem(QString::number(precioFinal, 'f', 2));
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
        row, 1, new QTableWidgetItem(nombreOnline.isEmpty() ? descTpv : nombreOnline));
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
          const QString num = o.value("number").toString(
              QString::number(o.value("id").toInt()));
          const QDateTime dt =
              QDateTime::fromString(o.value("date_created").toString(), Qt::ISODate);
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
          self->ui->tableWidgetPedidosWeb->setItem(i, 1, new QTableWidgetItem(fechaTxt));
          self->ui->tableWidgetPedidosWeb->setItem(i, 2, new QTableWidgetItem(clienteFinal));
          self->ui->tableWidgetPedidosWeb->setItem(i, 3, new QTableWidgetItem(estadoTxt));
          self->ui->tableWidgetPedidosWeb->setItem(i, 4, itemArts);
          self->ui->tableWidgetPedidosWeb->setItem(i, 5, itemTotal);
          self->ui->tableWidgetPedidosWeb->setItem(i, 6, new QTableWidgetItem(metodoPago));
        }

        self->ui->tableWidgetPedidosWeb->resizeColumnsToContents();
        self->ui->tableWidgetPedidosWeb->horizontalHeader()->setSectionResizeMode(
            2, QHeaderView::Stretch);

        const int totalTxt = (resp.totalItems >= 0) ? resp.totalItems : arr.size();
        self->ui->labelResumenPedidos->setText(tr("%1 pedido(s)").arg(totalTxt));
        self->ui->labelMensajeEstado->setText(
            tr("Pedidos online actualizados (%1 mostrado(s)).").arg(arr.size()));
      });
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

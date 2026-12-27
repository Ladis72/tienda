#include "dialogwoocommerce.h"
#include "gestoretiquetascatalogo.h"
#include "ui_dialogwoocommerce.h"
#include "configuracion.h"
#include "dialogconfigwoocommerce.h"
#include "syncmanager.h"

#include <QColor>
#include <QDate>
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QtMath>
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
  ui->comboBoxEstadoPedido->setItemData(0, QStringLiteral("pending,on-hold,processing"));
  ui->comboBoxEstadoPedido->setItemData(1, QStringLiteral("any"));
  ui->comboBoxEstadoPedido->setItemData(2, QStringLiteral("pending"));
  ui->comboBoxEstadoPedido->setItemData(3, QStringLiteral("processing"));
  ui->comboBoxEstadoPedido->setItemData(4, QStringLiteral("on-hold"));
  ui->comboBoxEstadoPedido->setItemData(5, QStringLiteral("completed"));
  ui->comboBoxEstadoPedido->setItemData(6, QStringLiteral("cancelled"));
  ui->comboBoxEstadoPedido->setCurrentIndex(0);

  connect(ui->tableWidgetPedidosWeb, &QTableWidget::cellDoubleClicked, this,
          [this](int, int) { on_pushButtonVerDetallePedido_clicked(); });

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

  connect(ui->tableWidgetArticulosLocales, &QTableWidget::itemChanged, this,
          [this](QTableWidgetItem *item) {
            if (m_pintandoTablaArticulos || !item || item->column() != 0)
              return;
            const int idx = item->data(Qt::UserRole).toInt();
            if (idx >= 0 && idx < m_filasArticulos.size()) {
              m_filasArticulos[idx].seleccionado =
                  (item->checkState() == Qt::Checked);
            }
          });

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

  // Control de permisos: la Tienda Online y su configuración se rigen por GestorPermisos
  // (por defecto solo rol 0 - Administrador).
  const bool tieneOnline =
      (conf && conf->permisos() && conf->permisos()->tiene("tienda_online"));
  const bool tieneConfigWc =
      (conf && conf->permisos() && conf->permisos()->tiene("config_woocommerce"));
  ui->tabWidgetWooCommerce->setEnabled(tieneOnline);
  ui->pushButtonConfigurar->setEnabled(tieneConfigWc);
  if (!tieneConfigWc) {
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

void DialogWooCommerce::seleccionarPestanaPedidos() {
  if (!ui || !ui->tabWidgetWooCommerce || !ui->tabPedidosWeb)
    return;
  const WooCommerceConfig cfg = m_wcClient->configuracion();
  const bool puedePedidos =
      (conf && conf->esTiendaPrincipal()) || cfg.permitirPedidosTiendaSecundaria;
  if (!puedePedidos)
    return;
  ui->tabWidgetWooCommerce->setCurrentWidget(ui->tabPedidosWeb);
  ui->comboBoxEstadoPedido->setCurrentIndex(0);
  cargarPedidosWeb();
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

  // Tabla 2: Artículos Locales / Comparación Web
  ui->tableWidgetArticulosLocales->setColumnCount(12);
  ui->tableWidgetArticulosLocales->setHorizontalHeaderLabels(
      {tr("Estado"), tr("Código (SKU)"), tr("WC ID"), tr("Nombre Web / TPV"),
       tr("Precio Base (€)"), tr("Dto. (%)"), tr("Precio Final (€)"),
       tr("Stock Origen"), tr("Reserva"), tr("Stock Web"), tr("Familia"),
       tr("Diferencias / Opciones")});
  ui->tableWidgetArticulosLocales->horizontalHeader()->setSectionResizeMode(
      3, QHeaderView::Interactive);
  ui->tableWidgetArticulosLocales->horizontalHeader()->setSectionResizeMode(
      11, QHeaderView::Stretch);
  ui->tableWidgetArticulosLocales->verticalHeader()->setVisible(false);

  // Tabla 3: Pedidos Online
  ui->tableWidgetPedidosWeb->setColumnCount(8);
  ui->tableWidgetPedidosWeb->setHorizontalHeaderLabels(
      {tr("Nº Pedido"), tr("Fecha"), tr("Cliente"), tr("Estado Web"),
       tr("Artículos"), tr("Total (€)"), tr("Método Pago"), tr("Estado TPV")});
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

  // Respetar la restricción de Pedidos Online (solo tienda principal salvo que se active expresamente)
  const bool puedePedidos =
      (conf && conf->esTiendaPrincipal()) || cfg.permitirPedidosTiendaSecundaria;
  const int idxPedTab = ui->tabWidgetWooCommerce->indexOf(ui->tabPedidosWeb);
  if (idxPedTab >= 0) {
    ui->tabWidgetWooCommerce->setTabVisible(idxPedTab, puedePedidos);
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
          self->ui->pushButtonPrevWeb->setEnabled(self->m_paginaWebActual > 1);
          self->ui->pushButtonNextWeb->setEnabled(
              self->m_paginaWebActual < self->m_totalPaginasWeb);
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

  // Consultar mapa de stock consolidado en nube si origenStock == "nube_total"
  const WooCommerceConfig cfg = m_wcClient->configuracion();
  QHash<QString, int> stockNubePorCod;
  bool usandoStockNube = false;
  if (cfg.origenStock == QLatin1String("nube_total")) {
    baseDatos bdHelper;
    QSqlDatabase dbNube = bdHelper.obtenerConexionNube();
    if (dbNube.isValid() && dbNube.isOpen()) {
      QSqlQuery qSt(dbNube);
      if (qSt.exec("SELECT cod, COALESCE(SUM(cantidad), 0) FROM stock_tiendas_nube GROUP BY cod")) {
        while (qSt.next()) {
          stockNubePorCod.insert(qSt.value(0).toString().trimmed(), qSt.value(1).toInt());
        }
        usandoStockNube = true;
      }
    }
  }

  QString sql = QStringLiteral(
      "SELECT a.*, f.descripcion AS familia_nombre, f.wc_category_id AS fam_wc_cat_id, "
      "fab.nombre AS fabricante_nombre "
      "FROM articulos a "
      "LEFT JOIN familias f ON a.familia = f.id "
      "LEFT JOIN fabricantes fab ON a.fabricante = fab.id "
      "WHERE 1=1");

  const bool soloWeb = ui->checkBoxSoloDisponiblesOnline->isChecked();
  if (soloWeb) {
    // Incluir también artículos ya enlazados con WooCommerce para detectar si deben pasar a borrador
    sql += QStringLiteral(" AND (a.disponible_online = 1 OR (a.wc_product_id IS NOT NULL AND a.wc_product_id > 0))");
  }

  const QString filtro = ui->lineEditBuscarLocal->text().trimmed();
  if (!filtro.isEmpty()) {
    sql += QStringLiteral(
        " AND (a.cod LIKE :f OR a.descripcion LIKE :f OR a.nombre_online LIKE :f)");
  }
  sql += QStringLiteral(
      " ORDER BY COALESCE(NULLIF(a.nombre_online, ''), a.descripcion) ASC");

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

  m_filasArticulos.clear();
  m_catalogoComparado = false;
  baseDatos bdImagen;

  while (q.next()) {
    const QSqlRecord rec = q.record();
    ArticuloLocalWebRow loc;
    loc.cod = rec.value("cod").toString().trimmed();
    loc.descripcionTpv = rec.value("descripcion").toString().trimmed();
    loc.notas = rec.value("notas").toString();
    loc.pvp = rec.value("pvp").toDouble();
    loc.iva = rec.value("iva").toInt();
    const int stockLocal = rec.value("stock").toInt();
    loc.stockOrigen = (usandoStockNube && stockNubePorCod.contains(loc.cod))
                          ? stockNubePorCod.value(loc.cod)
                          : stockLocal;
    loc.familiaId = rec.value("familia").toInt();
    loc.familiaNombre = rec.value("familia_nombre").toString().trimmed();
    loc.wcCategoryId = rec.value("fam_wc_cat_id").toInt();
    loc.fabricanteNombre = rec.value("fabricante_nombre").toString().trimmed();
    loc.formato = rec.value("formato").toString().trimmed();
    loc.cantFormato = rec.value("cantformato").toDouble();
    const QDateTime dtUpd = rec.value("updated_at").toDateTime();
    loc.updatedAtStr = dtUpd.isValid()
                           ? dtUpd.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"))
                           : QString();
    loc.fotoBd = rec.value("foto").toString().trimmed();
    loc.rutaFotoLocal =
        loc.fotoBd.isEmpty() ? QString() : bdImagen.resolverRutaImagen(loc.fotoBd);
    loc.hashFotoLocal =
        (!loc.rutaFotoLocal.isEmpty() && QFile::exists(loc.rutaFotoLocal))
            ? baseDatos::calcularSha256Archivo(loc.rutaFotoLocal)
            : QString();
    loc.online = baseDatos::extraerDatosOnline(rec);

    QStringList opciones;
    opciones << (loc.online.disponibleOnline ? tr("Web") : tr("Local"));
    if (loc.online.destacadoOnline)
      opciones << tr("Destacado");
    if (loc.online.permitirSinStock)
      opciones << tr("Encargo");
    if (loc.online.soloRecogidaTienda)
      opciones << tr("Recogida");
    if (loc.online.envioFrio)
      opciones << tr("Frío");
    if (usandoStockNube)
      opciones << tr("Stock Nube");

    FilaComparacionArticulo fila;
    fila.estado = EstadoSyncArticulo::SoloLocal;
    fila.local = loc;
    fila.detalle = opciones.join(QStringLiteral(", "));
    m_filasArticulos.append(fila);
  }

  pintarTablaArticulosSync();
}

void DialogWooCommerce::pintarTablaArticulosSync() {
  int nNuevos = 0, nAct = 0, nBorr = 0, nOk = 0;
  for (const auto &f : m_filasArticulos) {
    if (f.estado == EstadoSyncArticulo::NuevoParaPublicar) ++nNuevos;
    else if (f.estado == EstadoSyncArticulo::ActualizarEnWeb) ++nAct;
    else if (f.estado == EstadoSyncArticulo::PasarABorrador) ++nBorr;
    else if (f.estado == EstadoSyncArticulo::EnlazadoAlDia) ++nOk;
  }

  if (m_catalogoComparado) {
    ui->labelResumenLocal->setText(
        tr("Nuevos: %1 | Act.: %2 | Borrador: %3 | OK: %4")
            .arg(nNuevos).arg(nAct).arg(nBorr).arg(nOk));
  } else {
    ui->labelResumenLocal->setText(tr("%1 artículo(s)").arg(m_filasArticulos.size()));
  }

  m_pintandoTablaArticulos = true;
  ui->tableWidgetArticulosLocales->setRowCount(m_filasArticulos.size());

  for (int i = 0; i < m_filasArticulos.size(); ++i) {
    const FilaComparacionArticulo &f = m_filasArticulos[i];
    const ArticuloLocalWebRow &loc = f.local;
    const double precioBase = (loc.online.precioOnline > 0.0) ? loc.online.precioOnline : loc.pvp;
    const double precioFinal = precioBase * (1.0 - (loc.online.descuentoOnline / 100.0));
    const int stockWeb = qMax(0, loc.stockOrigen - loc.online.stockMinimoOnline);
    const QString wcIdTxt = (f.tieneWeb && f.web.wcId > 0)
                                ? QString::number(f.web.wcId)
                                : (loc.online.wcProductId > 0
                                       ? QString::number(loc.online.wcProductId)
                                       : QStringLiteral("-"));

    auto *itemEstado = new QTableWidgetItem(textoEstadoSyncArticulo(f.estado));
    itemEstado->setData(Qt::UserRole, i);
    if (m_catalogoComparado) {
      itemEstado->setFlags(itemEstado->flags() | Qt::ItemIsUserCheckable);
      itemEstado->setCheckState(f.seleccionado ? Qt::Checked : Qt::Unchecked);
    }

    QColor bg("#ffffff");
    if (f.estado == EstadoSyncArticulo::NuevoParaPublicar) bg = QColor("#e8f5e9");
    else if (f.estado == EstadoSyncArticulo::ActualizarEnWeb) bg = QColor("#fff8e1");
    else if (f.estado == EstadoSyncArticulo::PasarABorrador) bg = QColor("#ffebee");
    else if (f.estado == EstadoSyncArticulo::SoloLocal) bg = QColor("#f5f5f5");
    itemEstado->setBackground(bg);

    auto *itemWcId = new QTableWidgetItem(wcIdTxt);
    itemWcId->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
    auto *itemBase = new QTableWidgetItem(QString::number(precioBase, 'f', 2));
    itemBase->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
    auto *itemDto = new QTableWidgetItem(QString::number(loc.online.descuentoOnline, 'f', 2));
    itemDto->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
    auto *itemFinal = new QTableWidgetItem(QString::number(precioFinal, 'f', 2));
    itemFinal->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
    auto *itemStockOr = new QTableWidgetItem(QString::number(loc.stockOrigen));
    itemStockOr->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
    auto *itemRes = new QTableWidgetItem(QString::number(loc.online.stockMinimoOnline));
    itemRes->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
    auto *itemStockWeb = new QTableWidgetItem(QString::number(stockWeb));
    itemStockWeb->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);

    ui->tableWidgetArticulosLocales->setItem(i, 0, itemEstado);
    ui->tableWidgetArticulosLocales->setItem(i, 1, new QTableWidgetItem(loc.cod));
    ui->tableWidgetArticulosLocales->setItem(i, 2, itemWcId);
    ui->tableWidgetArticulosLocales->setItem(
        i, 3,
        new QTableWidgetItem(loc.online.nombreOnline.isEmpty()
                                 ? loc.descripcionTpv
                                 : loc.online.nombreOnline));
    ui->tableWidgetArticulosLocales->setItem(i, 4, itemBase);
    ui->tableWidgetArticulosLocales->setItem(i, 5, itemDto);
    ui->tableWidgetArticulosLocales->setItem(i, 6, itemFinal);
    ui->tableWidgetArticulosLocales->setItem(i, 7, itemStockOr);
    ui->tableWidgetArticulosLocales->setItem(i, 8, itemRes);
    ui->tableWidgetArticulosLocales->setItem(i, 9, itemStockWeb);
    ui->tableWidgetArticulosLocales->setItem(i, 10, new QTableWidgetItem(loc.familiaNombre));
    ui->tableWidgetArticulosLocales->setItem(i, 11, new QTableWidgetItem(f.detalle));
  }

  ui->tableWidgetArticulosLocales->resizeColumnsToContents();
  ui->tableWidgetArticulosLocales->horizontalHeader()->setSectionResizeMode(
      11, QHeaderView::Stretch);
  m_pintandoTablaArticulos = false;
}

void DialogWooCommerce::on_pushButtonCompararCatalogo_clicked() {
  if (m_artPublicacionEnCurso || m_catSyncEnCurso)
    return;
  compararCatalogoConWeb();
}

void DialogWooCommerce::compararCatalogoConWeb() {
  const WooCommerceConfig cfg = m_wcClient->configuracion();
  if (!cfg.habilitado || !cfg.tieneCredenciales()) {
    ui->labelMensajeEstado->setText(
        tr("Activa WooCommerce y configura las claves API antes de comparar el catálogo."));
    return;
  }

  cargarArticulosLocales();
  if (m_filasArticulos.isEmpty()) {
    ui->labelMensajeEstado->setText(tr("No hay artículos locales que coincidan con el filtro actual."));
    return;
  }

  ui->pushButtonCompararCatalogo->setEnabled(false);
  ui->pushButtonPublicarArticulos->setEnabled(false);
  ui->pushButtonSyncCategorias->setEnabled(false);
  ui->labelMensajeEstado->setText(tr("Descargando categorías y productos de WooCommerce..."));

  QPointer<DialogWooCommerce> self(this);
  m_wcClient->listarTodasLasCategorias(
      [self](bool okCat, const QJsonArray &catsJson, const QString &errCat) {
        if (!self)
          return;
        if (!okCat) {
          self->ui->pushButtonCompararCatalogo->setEnabled(true);
          self->ui->pushButtonPublicarArticulos->setEnabled(true);
          self->ui->pushButtonSyncCategorias->setEnabled(true);
          self->ui->labelMensajeEstado->setText(
              tr("Error descargando categorías web: %1").arg(errCat));
          return;
        }

        QHash<QString, int> wcCatPorNombre;
        for (const QJsonValue &v : catsJson) {
          const QJsonObject c = v.toObject();
          const int cid = c.value("id").toInt();
          const QString cname = c.value("name").toString().trimmed().toLower();
          if (cid > 0 && !cname.isEmpty()) {
            wcCatPorNombre.insert(cname, cid);
          }
        }

        self->m_wcClient->listarTodosLosProductos(
            [self, wcCatPorNombre](bool okProd, const QJsonArray &prodsJson,
                                   const QString &errProd) {
              if (!self)
                return;
              self->ui->pushButtonCompararCatalogo->setEnabled(true);
              self->ui->pushButtonPublicarArticulos->setEnabled(true);
              self->ui->pushButtonSyncCategorias->setEnabled(true);

              if (!okProd) {
                self->ui->labelMensajeEstado->setText(
                    tr("Error descargando productos web: %1").arg(errProd));
                return;
              }

              QHash<int, ProductoWebResumen> webPorId;
              QHash<QString, ProductoWebResumen> webPorSku;
              for (const QJsonValue &v : prodsJson) {
                const QJsonObject p = v.toObject();
                ProductoWebResumen w;
                w.wcId = p.value("id").toInt();
                w.sku = p.value("sku").toString().trimmed();
                w.name = p.value("name").toString().trimmed();
                w.status = p.value("status").toString().trimmed();
                w.regularPrice = p.value("regular_price").toString().toDouble();
                const QString saleStr = p.value("sale_price").toString().trimmed();
                w.tieneSalePrice = !saleStr.isEmpty();
                w.salePrice = w.tieneSalePrice ? saleStr.toDouble() : 0.0;
                const QJsonValue stVal = p.value("stock_quantity");
                w.tieneStock = !stVal.isNull() && !stVal.isUndefined();
                w.stockQty = w.tieneStock ? stVal.toInt() : 0;
                const QJsonArray imgs = p.value(QStringLiteral("images")).toArray();
                w.wcImageId = imgs.isEmpty()
                                  ? 0
                                  : imgs.first().toObject().value(QStringLiteral("id")).toInt();
                w.featured = p.value(QStringLiteral("featured")).toBool();
                w.weightKg = p.value(QStringLiteral("weight")).toString().trimmed().toDouble();
                const QJsonArray catsArr = p.value(QStringLiteral("categories")).toArray();
                for (const QJsonValue &cv : catsArr) {
                  const int cid = cv.toObject().value(QStringLiteral("id")).toInt();
                  if (cid > 0)
                    w.categoryIds.append(cid);
                }

                if (w.wcId > 0) webPorId.insert(w.wcId, w);
                if (!w.sku.isEmpty()) webPorSku.insert(w.sku, w);
              }

              const WooCommerceConfig cfgActual = self->m_wcClient->configuracion();
              QSqlDatabase dbLocAdopt = conf ? QSqlDatabase::database(conf->getConexionLocal())
                                             : QSqlDatabase();
              int nAdoptadas = 0;
              for (auto &fila : self->m_filasArticulos) {
                // Auto-enlazar en memoria la categoría de WooCommerce por nombre si aún no estaba guardada
                if (fila.local.wcCategoryId <= 0 && !fila.local.familiaNombre.isEmpty()) {
                  const QString keyNom = fila.local.familiaNombre.trimmed().toLower();
                  if (wcCatPorNombre.contains(keyNom)) {
                    fila.local.wcCategoryId = wcCatPorNombre.value(keyNom);
                  }
                }

                // Cruzar por wc_product_id → sku (= cod)
                bool encontrado = false;
                if (fila.local.online.wcProductId > 0 &&
                    webPorId.contains(fila.local.online.wcProductId)) {
                  fila.web = webPorId.value(fila.local.online.wcProductId);
                  encontrado = true;
                } else if (webPorSku.contains(fila.local.cod)) {
                  fila.web = webPorSku.value(fila.local.cod);
                  encontrado = true;
                }

                fila.tieneWeb = encontrado;
                fila.seleccionado = false;

                const double precioBase =
                    (fila.local.online.precioOnline > 0.0)
                        ? fila.local.online.precioOnline
                        : fila.local.pvp;
                const bool tieneDto =
                    (fila.local.online.descuentoOnline > 0.0 &&
                     fila.local.online.descuentoOnline < 100.0);
                const double precioFinal =
                    tieneDto ? precioBase * (1.0 - fila.local.online.descuentoOnline / 100.0)
                             : 0.0;
                const int stockWeb = qMax(0, fila.local.stockOrigen - fila.local.online.stockMinimoOnline);

                if (!encontrado) {
                  if (fila.local.online.disponibleOnline) {
                    fila.estado = EstadoSyncArticulo::NuevoParaPublicar;
                    fila.detalle = tr("No existe en web (listo para publicar)");
                  } else {
                    fila.estado = EstadoSyncArticulo::SoloLocal;
                    fila.detalle = tr("Solo local");
                  }
                  continue;
                }

                // Existe en la web: comprobar si debe pasar a borrador o si hay diferencias
                if (!fila.local.online.disponibleOnline &&
                    cfgActual.ocultarSiNoDisponible &&
                    fila.web.status == QLatin1String("publish")) {
                  fila.estado = EstadoSyncArticulo::PasarABorrador;
                  fila.detalle = tr("Desmarcado para web → pasar a borrador");
                  continue;
                }

                QStringList diffs;
                if (fila.local.online.wcProductId != fila.web.wcId)
                  diffs << tr("Sin enlazar WC ID");
                if (qFabs(fila.web.regularPrice - precioBase) > 0.01)
                  diffs << tr("Precio (%1→%2)")
                               .arg(fila.web.regularPrice, 0, 'f', 2)
                               .arg(precioBase, 0, 'f', 2);
                if (tieneDto) {
                  if (!fila.web.tieneSalePrice || qFabs(fila.web.salePrice - precioFinal) > 0.01)
                    diffs << tr("Oferta (→%1)").arg(precioFinal, 0, 'f', 2);
                } else if (fila.web.tieneSalePrice) {
                  diffs << tr("Quitar oferta");
                }
                if (!fila.web.tieneStock || fila.web.stockQty != stockWeb)
                  diffs << tr("Stock (%1→%2)").arg(fila.web.stockQty).arg(stockWeb);
                if (fila.local.online.disponibleOnline &&
                    fila.web.status != QLatin1String("publish"))
                  diffs << tr("Estado (%1→publish)").arg(fila.web.status);
                if (fila.local.online.destacadoOnline != fila.web.featured)
                  diffs << tr("Destacado");

                // Adopción inicial automática de fotos ya existentes en WooCommerce:
                // evita resubir los artículos actuales y permite detectar cualquier cambio futuro por SHA-256.
                if (!fila.local.hashFotoLocal.isEmpty() &&
                    fila.local.online.wcMediaId <= 0 &&
                    fila.local.online.wcMediaHash.isEmpty() &&
                    fila.web.wcImageId > 0) {
                  if (baseDatos::actualizarEstadoMediaWoo(
                          dbLocAdopt, fila.local.cod, fila.web.wcId, true,
                          fila.web.wcImageId, fila.local.hashFotoLocal)) {
                    fila.local.online.wcProductId = fila.web.wcId;
                    fila.local.online.wcMediaId = fila.web.wcImageId;
                    fila.local.online.wcMediaHash = fila.local.hashFotoLocal;
                    ++nAdoptadas;
                  }
                }

                // Nota: no marcamos diferencias de nombre, categoría, peso o foto como
                // pendientes rutinarios para no sobrescribir mejoras ya hechas en la web.

                if (diffs.isEmpty()) {
                  fila.estado = EstadoSyncArticulo::EnlazadoAlDia;
                  fila.detalle = tr("Al día en WooCommerce");
                } else {
                  fila.estado = EstadoSyncArticulo::ActualizarEnWeb;
                  fila.detalle = diffs.join(QStringLiteral(", "));
                }
              }

              if (nAdoptadas > 0) {
                if (auto *sm = SyncManager::instance()) {
                  sm->sincronizar();
                }
              }

              self->m_catalogoComparado = true;
              self->pintarTablaArticulosSync();
              QString msgComp =
                  tr("Comparación de catálogo completada (%1 producto(s) en la web).")
                      .arg(prodsJson.size());
              if (nAdoptadas > 0) {
                msgComp += tr(" %1 foto(s) existente(s) enlazadas por huella SHA-256.")
                               .arg(nAdoptadas);
              }
              self->ui->labelMensajeEstado->setText(msgComp);
            });
      });
}

void DialogWooCommerce::on_pushButtonMarcarArtPendientes_clicked() {
  for (auto &f : m_filasArticulos) {
    f.seleccionado = (f.estado == EstadoSyncArticulo::NuevoParaPublicar ||
                      f.estado == EstadoSyncArticulo::ActualizarEnWeb ||
                      f.estado == EstadoSyncArticulo::PasarABorrador);
  }
  pintarTablaArticulosSync();
}

void DialogWooCommerce::on_pushButtonDesmarcarArticulos_clicked() {
  for (auto &f : m_filasArticulos) {
    f.seleccionado = false;
  }
  pintarTablaArticulosSync();
}

void DialogWooCommerce::on_pushButtonSyncCategorias_clicked() {
  if (m_catSyncEnCurso || m_artPublicacionEnCurso)
    return;

  const WooCommerceConfig cfg = m_wcClient->configuracion();
  if (!cfg.habilitado || !cfg.tieneCredenciales()) {
    ui->labelMensajeEstado->setText(
        tr("Activa WooCommerce y configura las claves API antes de sincronizar categorías."));
    return;
  }
  if (!conf)
    return;
  QSqlDatabase db = QSqlDatabase::database(conf->getConexionLocal());
  if (!db.isValid() || !db.isOpen())
    return;

  ui->pushButtonSyncCategorias->setEnabled(false);
  ui->labelMensajeEstado->setText(tr("Descargando categorías de WooCommerce..."));

  QPointer<DialogWooCommerce> self(this);
  m_wcClient->listarTodasLasCategorias(
      [self](bool ok, const QJsonArray &catsJson, const QString &error) {
        if (!self)
          return;
        if (!ok) {
          self->ui->pushButtonSyncCategorias->setEnabled(true);
          self->ui->labelMensajeEstado->setText(
              tr("Error descargando categorías: %1").arg(error));
          return;
        }

        QHash<QString, int> wcCatPorNombre;
        for (const QJsonValue &v : catsJson) {
          const QJsonObject c = v.toObject();
          const int cid = c.value("id").toInt();
          const QString nom = c.value("name").toString().trimmed().toLower();
          if (cid > 0 && !nom.isEmpty()) {
            wcCatPorNombre.insert(nom, cid);
          }
        }

        QSqlDatabase dbLoc = QSqlDatabase::database(conf->getConexionLocal());
        // 1. Enlazar familias locales que ya existen en WooCommerce por nombre
        QSqlQuery qFam(dbLoc);
        self->m_catEnlazadas = 0;
        if (qFam.exec("SELECT id, descripcion, wc_category_id FROM familias")) {
          while (qFam.next()) {
            const int idFam = qFam.value(0).toInt();
            const QString desc = qFam.value(1).toString().trimmed();
            const int wcActual = qFam.value(2).toInt();
            const int wcMatch = wcCatPorNombre.value(desc.toLower(), 0);
            if (wcMatch > 0 && wcActual != wcMatch) {
              QSqlQuery qUpd(dbLoc);
              qUpd.prepare("UPDATE familias SET wc_category_id = ? WHERE id = ?");
              qUpd.addBindValue(wcMatch);
              qUpd.addBindValue(idFam);
              if (qUpd.exec())
                ++self->m_catEnlazadas;
            }
          }
        }

        // 2. Buscar familias con artículos disponible_online = 1 que aún no existen en WooCommerce
        self->m_colaCategoriasCrear.clear();
        QSqlQuery qPend(dbLoc);
        if (qPend.exec(
                "SELECT DISTINCT f.id, f.descripcion "
                "FROM familias f "
                "INNER JOIN articulos a ON a.familia = f.id "
                "WHERE a.disponible_online = 1 "
                "AND (f.wc_category_id IS NULL OR f.wc_category_id <= 0) "
                "AND TRIM(COALESCE(f.descripcion, '')) <> ''")) {
          while (qPend.next()) {
            self->m_colaCategoriasCrear.append(
                {qPend.value(0).toInt(), qPend.value(1).toString().trimmed()});
          }
        }

        if (self->m_colaCategoriasCrear.isEmpty()) {
          self->ui->pushButtonSyncCategorias->setEnabled(true);
          QMessageBox::information(
              self, tr("Categorías sincronizadas"),
              tr("Se enlazaron %1 categoría(s) existente(s) por nombre.\n"
                 "No hay nuevas categorías pendientes de crear en WooCommerce.")
                  .arg(self->m_catEnlazadas));
          self->ui->labelMensajeEstado->setText(
              tr("Categorías sincronizadas (%1 enlazada(s)).").arg(self->m_catEnlazadas));
          return;
        }

        QStringList nombresCrear;
        for (const auto &par : self->m_colaCategoriasCrear) nombresCrear << par.second;

        if (QMessageBox::question(
                self, tr("Crear categorías en WooCommerce"),
                tr("Se enlazaron %1 categoría(s) ya existente(s).\n\n"
                   "Faltan %2 categoría(s) con artículos online por crear en WooCommerce:\n• %3\n\n"
                   "¿Deseas crearlas ahora?")
                    .arg(self->m_catEnlazadas)
                    .arg(self->m_colaCategoriasCrear.size())
                    .arg(nombresCrear.join(QStringLiteral("\n• "))),
                QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes) {
          if (self) {
            self->ui->pushButtonSyncCategorias->setEnabled(true);
          }
          return;
        }
        if (!self)
          return;

        self->m_catCreadas = 0;
        self->m_catErrores = 0;
        self->m_catSyncEnCurso = true;
        self->procesarSiguienteCategoriaCrear(0);
      });
}

void DialogWooCommerce::procesarSiguienteCategoriaCrear(int pos) {
  if (pos >= m_colaCategoriasCrear.size()) {
    m_catSyncEnCurso = false;
    ui->pushButtonSyncCategorias->setEnabled(true);
    if (m_catEnlazadas > 0 || m_catCreadas > 0) {
      if (auto *sm = SyncManager::instance()) {
        sm->sincronizar();
      }
      cargarArticulosLocales();
    }
    QMessageBox::information(
        this, tr("Categorías sincronizadas"),
        tr("Enlazadas existentes: %1\nCreadas en WooCommerce: %2\nErrores: %3")
            .arg(m_catEnlazadas)
            .arg(m_catCreadas)
            .arg(m_catErrores));
    ui->labelMensajeEstado->setText(
        tr("Categorías sincronizadas (creadas: %1, enlazadas: %2).")
            .arg(m_catCreadas)
            .arg(m_catEnlazadas));
    return;
  }

  const auto par = m_colaCategoriasCrear.at(pos);
  ui->labelMensajeEstado->setText(
      tr("Creando categoría %1/%2: %3...")
          .arg(pos + 1)
          .arg(m_colaCategoriasCrear.size())
          .arg(par.second));

  QPointer<DialogWooCommerce> self(this);
  m_wcClient->crearCategoria(
      par.second, 0, [self, pos, par](const WooCommerceRespuesta &resp) {
        if (!self)
          return;
        if (resp.ok) {
          const int newId = resp.json.object().value("id").toInt();
          if (newId > 0 && conf) {
            QSqlDatabase dbLoc = QSqlDatabase::database(conf->getConexionLocal());
            QSqlQuery qUpd(dbLoc);
            qUpd.prepare("UPDATE familias SET wc_category_id = ? WHERE id = ?");
            qUpd.addBindValue(newId);
            qUpd.addBindValue(par.first);
            qUpd.exec();
          }
          ++self->m_catCreadas;
        } else {
          ++self->m_catErrores;
        }
        self->procesarSiguienteCategoriaCrear(pos + 1);
      });
}

void DialogWooCommerce::on_pushButtonPublicarArticulos_clicked() {
  if (m_artPublicacionEnCurso || m_catSyncEnCurso)
    return;
  if (!m_catalogoComparado) {
    QMessageBox::information(
        this, tr("Comparación previa requerida"),
        tr("Pulsa primero 'Comparar con Web' para detectar qué artículos son nuevos, "
           "tienen diferencias o deben pasar a borrador."));
    return;
  }

  // Recoger checkboxes actuales desde la tabla
  for (int r = 0; r < ui->tableWidgetArticulosLocales->rowCount(); ++r) {
    QTableWidgetItem *item = ui->tableWidgetArticulosLocales->item(r, 0);
    if (!item || !(item->flags() & Qt::ItemIsUserCheckable))
      continue;
    const int idx = item->data(Qt::UserRole).toInt();
    if (idx >= 0 && idx < m_filasArticulos.size()) {
      m_filasArticulos[idx].seleccionado = (item->checkState() == Qt::Checked);
    }
  }

  // Determinar los artículos elegidos (checkboxes marcados o, en su defecto, filas seleccionadas)
  QVector<int> elegidos;
  for (int i = 0; i < m_filasArticulos.size(); ++i) {
    if (m_filasArticulos[i].seleccionado)
      elegidos.append(i);
  }
  if (elegidos.isEmpty() && ui->tableWidgetArticulosLocales->selectionModel()) {
    const QModelIndexList filasSel =
        ui->tableWidgetArticulosLocales->selectionModel()->selectedRows();
    for (const QModelIndex &midx : filasSel) {
      QTableWidgetItem *item = ui->tableWidgetArticulosLocales->item(midx.row(), 0);
      if (!item)
        continue;
      const int idx = item->data(Qt::UserRole).toInt();
      if (idx >= 0 && idx < m_filasArticulos.size() && !elegidos.contains(idx)) {
        elegidos.append(idx);
      }
    }
  }

  int nCrear = 0, nAct = 0, nBorr = 0;
  int nNuevosSinCategoria = 0;
  int nFotosBajaRes = 0;
  m_colaPublicarIndices.clear();
  for (int idx : elegidos) {
    const auto &f = m_filasArticulos[idx];
    if (f.estado == EstadoSyncArticulo::PasarABorrador) {
      ++nBorr;
      m_colaPublicarIndices.append(idx);
    } else if (f.tieneWeb) {
      ++nAct;
      m_colaPublicarIndices.append(idx);
    } else {
      ++nCrear;
      if (f.local.wcCategoryId <= 0)
        ++nNuevosSinCategoria;
      m_colaPublicarIndices.append(idx);
    }
  }

  if (m_colaPublicarIndices.isEmpty()) {
    QMessageBox::information(
        this, tr("Sin selección"),
        tr("Marca la casilla o selecciona la fila de al menos un artículo para publicar o actualizar."));
    return;
  }

  const WooCommerceConfig cfg = m_wcClient->configuracion();
  const bool actualizarFicha =
      ui->checkBoxActualizarFichaCompleta->isChecked();
  const bool sobrescribirImagenes = ui->checkBoxForzarImagenes->isChecked();

  // Comprobar resolución mínima (500x500 px) en los productos cuyas imágenes se van a subir
  for (int idx : m_colaPublicarIndices) {
    const auto &f = m_filasArticulos[idx];
    const bool esNuevo = !(f.tieneWeb && f.web.wcId > 0);
    if ((esNuevo || sobrescribirImagenes) && !f.local.rutaFotoLocal.isEmpty() &&
        QFile::exists(f.local.rutaFotoLocal)) {
      const InfoResolucionImagen infoRes =
          WooCommerceClient::verificarResolucionImagen(f.local.rutaFotoLocal);
      if (infoRes.valida && !infoRes.cumpleMinimoGmc)
        ++nFotosBajaRes;
    }
  }

  const QString infoFichaConfirm =
      actualizarFicha
          ? tr("Ficha/descripción: se SOBRESCRIBIRÁN título, descripción, categoría, peso y marca en existentes.")
          : tr("Ficha/descripción: en existentes solo se actualizan precio, stock, estado/visibilidad, GTIN y precio por unidad.");

  QString infoImgConfirm;
  if (!cfg.tieneCredencialesWpMedia()) {
    infoImgConfirm = tr("Imágenes: faltan credenciales de Medios WordPress; no se subirán fotos nuevas.");
  } else if (sobrescribirImagenes) {
    infoImgConfirm = tr("Imágenes: se subirán/sobrescribirán fotos en nuevos y existentes seleccionados.");
  } else {
    infoImgConfirm = tr("Imágenes: solo se subirán al crear productos nuevos (las fotos de existentes no se tocan).");
  }

  QStringList avisosExtra;
  if (nNuevosSinCategoria > 0) {
    avisosExtra << tr("⚠️ %1 producto(s) nuevo(s) sin categoría WooCommerce asignada (necesaria para el aviso legal RD 1487/2009).")
                       .arg(nNuevosSinCategoria);
  }
  if (nFotosBajaRes > 0) {
    avisosExtra << tr("⚠️ %1 imagen(es) por debajo de 500x500 px (riesgo de rechazo en Google Shopping).")
                       .arg(nFotosBajaRes);
  }
  const QString bloqueAvisos =
      avisosExtra.isEmpty()
          ? QString()
          : (QStringLiteral("\n\n") + avisosExtra.join(QLatin1Char('\n')));

  if (QMessageBox::question(
          this, tr("Confirmar publicación en WooCommerce"),
          tr("Se enviarán a WooCommerce:\n"
             "• %1 producto(s) nuevo(s) (ficha completa)\n"
             "• %2 actualización(es) de producto existente\n"
             "• %3 producto(s) a borrador\n\n"
             "%4\n%5%6\n\n¿Deseas continuar?")
              .arg(nCrear)
              .arg(nAct)
              .arg(nBorr)
              .arg(infoFichaConfirm, infoImgConfirm, bloqueAvisos),
          QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes) {
    return;
  }

  m_artCreados = 0;
  m_artActualizados = 0;
  m_artBorrador = 0;
  m_artFotosSubidas = 0;
  m_artFotosBorradas = 0;
  m_artErrores = 0;
  m_artMensajesError.clear();
  m_artPublicacionEnCurso = true;

  ui->pushButtonCompararCatalogo->setEnabled(false);
  ui->pushButtonSyncCategorias->setEnabled(false);
  ui->pushButtonPublicarArticulos->setEnabled(false);
  ui->checkBoxActualizarFichaCompleta->setEnabled(false);
  ui->checkBoxForzarImagenes->setEnabled(false);

  procesarSiguienteArticuloPublicar(0);
}

void DialogWooCommerce::procesarSiguienteArticuloPublicar(int pos) {
  if (pos >= m_colaPublicarIndices.size()) {
    m_artPublicacionEnCurso = false;
    ui->pushButtonCompararCatalogo->setEnabled(true);
    ui->pushButtonSyncCategorias->setEnabled(true);
    ui->pushButtonPublicarArticulos->setEnabled(true);
    ui->checkBoxActualizarFichaCompleta->setEnabled(true);
    ui->checkBoxForzarImagenes->setEnabled(true);

    if (auto *sm = SyncManager::instance()) {
      sm->sincronizar();
    }

    QString resumen =
        tr("Publicación finalizada.\n"
           "Creados: %1\n"
           "Actualizados: %2\n"
           "A borrador: %3\n"
           "Fotos subidas/actualizadas: %4\n"
           "Fotos borradas: %5\n"
           "Errores: %6")
            .arg(m_artCreados)
            .arg(m_artActualizados)
            .arg(m_artBorrador)
            .arg(m_artFotosSubidas)
            .arg(m_artFotosBorradas)
            .arg(m_artErrores);
    if (!m_artMensajesError.isEmpty()) {
      resumen += tr("\n\nDetalles:\n") +
                 m_artMensajesError.mid(0, 10).join(QLatin1Char('\n'));
    }
    QPointer<DialogWooCommerce> selfFin(this);
    QMessageBox::information(this, tr("Publicación en WooCommerce"), resumen);
    if (!selfFin)
      return;
    compararCatalogoConWeb();
    return;
  }

  const int idx = m_colaPublicarIndices.at(pos);
  const FilaComparacionArticulo fila = m_filasArticulos.at(idx);
  const ArticuloLocalWebRow &loc = fila.local;
  const int stockWeb = qMax(0, loc.stockOrigen - loc.online.stockMinimoOnline);
  const bool publicar = (fila.estado != EstadoSyncArticulo::PasarABorrador) &&
                        loc.online.disponibleOnline;
  const WooCommerceConfig cfg = m_wcClient->configuracion();
  const bool esNuevo = !(fila.tieneWeb && fila.web.wcId > 0);
  const bool fichaCompleta =
      esNuevo || ui->checkBoxActualizarFichaCompleta->isChecked();
  const bool tocarImagen = esNuevo || ui->checkBoxForzarImagenes->isChecked();
  const bool forzarFoto = ui->checkBoxForzarImagenes->isChecked();
  const ModoActualizacionWoo modo =
      fichaCompleta ? ModoActualizacionWoo::Completo
                    : ModoActualizacionWoo::Rutinario;

  ui->labelMensajeEstado->setText(
      tr("Enviando artículo %1/%2: %3...")
          .arg(pos + 1)
          .arg(m_colaPublicarIndices.size())
          .arg(loc.cod));

  QPointer<DialogWooCommerce> self(this);
  auto enviarProducto =
      [self, pos, fila, loc, stockWeb, publicar, cfg, fichaCompleta, modo](
          AccionImagenWoo accionImg, int mediaIdEnviar, bool actualizarMediaBd,
          int mediaIdGuardar, const QString &hashGuardar,
          int mediaIdEliminarSiOk, bool esSubidaFoto, bool esBorradoFoto) {
        if (!self || !self->m_wcClient)
          return;

        auto ejecutarEnvio =
            [self, pos, fila, loc, stockWeb, publicar, cfg, modo, accionImg,
             mediaIdEnviar, actualizarMediaBd, mediaIdGuardar, hashGuardar,
             mediaIdEliminarSiOk, esSubidaFoto,
             esBorradoFoto](int wcBrandId) {
              if (!self)
                return;
              const QSqlDatabase dbTags =
                  (conf && !conf->getConexionLocal().isEmpty())
                      ? QSqlDatabase::database(conf->getConexionLocal())
                      : QSqlDatabase::database(QStringLiteral("DB"));
              const QList<int> wcTagIds =
                  GestorEtiquetasCatalogo::obtenerWcTagIdsArticulo(dbTags,
                                                                   loc.cod);
              const QJsonObject payload =
                  WooCommerceClient::construirPayloadProducto(
                      loc.cod, loc.descripcionTpv, loc.notas, loc.pvp, loc.iva,
                      stockWeb, loc.familiaId, loc.wcCategoryId,
                      loc.fabricanteNombre, loc.online, publicar,
                      loc.updatedAtStr, accionImg, mediaIdEnviar,
                      cfg.preciosConIva, loc.formato, loc.cantFormato,
                      wcBrandId, modo, wcTagIds);

              auto alTerminar = [self, pos, fila, cfg, actualizarMediaBd,
                                 mediaIdGuardar, hashGuardar,
                                 mediaIdEliminarSiOk, esSubidaFoto,
                                 esBorradoFoto](const WooCommerceRespuesta &resp) {
                if (!self)
                  return;
                if (!resp.ok) {
                  ++self->m_artErrores;
                  self->m_artMensajesError
                      << tr("%1: %2").arg(fila.local.cod, resp.error);
                  // Evitar dejar huérfana la imagen recién subida a WP si falló crear/actualizar el producto
                  if (esSubidaFoto && mediaIdGuardar > 0 &&
                      cfg.tieneCredencialesWpMedia() && self->m_wcClient) {
                    self->m_wcClient->eliminarImagenWp(
                        mediaIdGuardar, [](const WooCommerceRespuesta &) {});
                  }
                } else {
                  const int wcIdResp = resp.json.object().value("id").toInt();
                  if (fila.estado == EstadoSyncArticulo::NuevoParaPublicar)
                    ++self->m_artCreados;
                  else if (fila.estado == EstadoSyncArticulo::PasarABorrador)
                    ++self->m_artBorrador;
                  else
                    ++self->m_artActualizados;

                  if (esSubidaFoto)
                    ++self->m_artFotosSubidas;
                  if (esBorradoFoto)
                    ++self->m_artFotosBorradas;

                  if (wcIdResp > 0 && conf) {
                    QSqlDatabase dbLoc =
                        QSqlDatabase::database(conf->getConexionLocal());
                    baseDatos::actualizarEstadoMediaWoo(
                        dbLoc, fila.local.cod, wcIdResp, actualizarMediaBd,
                        mediaIdGuardar, hashGuardar);
                  }

                  if (mediaIdEliminarSiOk > 0 &&
                      cfg.tieneCredencialesWpMedia() && self->m_wcClient) {
                    const QString codLog = fila.local.cod;
                    self->m_wcClient->eliminarImagenWp(
                        mediaIdEliminarSiOk,
                        [codLog](const WooCommerceRespuesta &delResp) {
                          if (!delResp.ok) {
                            qWarning()
                                << "No se pudo borrar el medio antiguo WP para"
                                << codLog << ":" << delResp.error;
                          }
                        });
                  }
                }
                self->procesarSiguienteArticuloPublicar(pos + 1);
              };

              if (fila.tieneWeb && fila.web.wcId > 0) {
                self->m_wcClient->actualizarProducto(fila.web.wcId, payload,
                                                     alTerminar);
              } else {
                self->m_wcClient->crearProducto(payload, alTerminar);
              }
            };

        if (fichaCompleta) {
          self->m_wcClient->resolverMarcaWoo(loc.fabricanteNombre,
                                             ejecutarEnvio);
        } else {
          ejecutarEnvio(0);
        }
      };

  // No tocar imágenes de productos ya existentes salvo que el usuario lo pida explícitamente
  if (!tocarImagen) {
    enviarProducto(AccionImagenWoo::NoTocar, 0, false, 0, QString(), 0, false,
                   false);
    return;
  }

  // Decisión sobre la imagen del producto:
  const bool fotoBdSinArchivoLocal =
      (!loc.fotoBd.isEmpty() && loc.hashFotoLocal.isEmpty());

  if (fotoBdSinArchivoLocal) {
    // Seguridad: si falta el archivo en este disco, conservar la imagen web
    enviarProducto(AccionImagenWoo::NoTocar, 0, false, 0, QString(), 0, false,
                   false);
    return;
  }

  if (loc.fotoBd.isEmpty()) {
    // Foto borrada localmente → quitar de la web y eliminar el archivo de WordPress
    if (fila.tieneWeb && (fila.web.wcImageId > 0 || loc.online.wcMediaId > 0)) {
      const int mediaBorrar =
          (loc.online.wcMediaId > 0) ? loc.online.wcMediaId : fila.web.wcImageId;
      if (!cfg.tieneCredencialesWpMedia()) {
        m_artMensajesError
            << tr("%1 (foto): quitada del producto, pero faltan credenciales WP para borrar el archivo.")
                   .arg(loc.cod);
      }
      enviarProducto(AccionImagenWoo::BorrarImagen, 0, true, 0, QString(),
                     mediaBorrar, false, true);
    } else {
      const bool limpiarSucio =
          (loc.online.wcMediaId > 0 || !loc.online.wcMediaHash.isEmpty());
      enviarProducto(AccionImagenWoo::NoTocar, 0, limpiarSucio, 0, QString(), 0,
                     false, false);
    }
    return;
  }

  // Hay archivo de foto local con SHA-256 válido
  const bool fotoYaEnlazadaYSinCambio =
      (loc.online.wcMediaId > 0 && loc.online.wcMediaHash == loc.hashFotoLocal &&
       !forzarFoto);
  if (fotoYaEnlazadaYSinCambio) {
    if (!fila.tieneWeb || fila.web.wcImageId <= 0) {
      enviarProducto(AccionImagenWoo::AsignarMediaId, loc.online.wcMediaId,
                     false, 0, QString(), 0, false, false);
    } else {
      enviarProducto(AccionImagenWoo::NoTocar, 0, false, 0, QString(), 0, false,
                     false);
    }
    return;
  }

  // Necesita subir imagen nueva/modificada o forzada
  if (!cfg.tieneCredencialesWpMedia()) {
    m_artMensajesError
        << tr("%1 (foto): faltan credenciales de Medios WordPress; foto no subida.")
               .arg(loc.cod);
    enviarProducto(AccionImagenWoo::NoTocar, 0, false, 0, QString(), 0, false,
                   false);
    return;
  }

  // Aviso no bloqueante si la imagen local está por debajo de 500x500 px (Google Merchant Center)
  if (!loc.rutaFotoLocal.isEmpty() && QFile::exists(loc.rutaFotoLocal)) {
    const InfoResolucionImagen infoRes =
        WooCommerceClient::verificarResolucionImagen(loc.rutaFotoLocal);
    if (infoRes.valida && !infoRes.cumpleMinimoGmc) {
      m_artMensajesError << tr("%1 (foto %2x%3): inferior a 500x500 px (Google Shopping)")
                                .arg(loc.cod)
                                .arg(infoRes.ancho)
                                .arg(infoRes.alto);
    }
  }

  ui->labelMensajeEstado->setText(
      tr("Subiendo imagen %1/%2: %3...")
          .arg(pos + 1)
          .arg(m_colaPublicarIndices.size())
          .arg(loc.cod));
  const QString ext = QFileInfo(loc.rutaFotoLocal).suffix().toLower();
  const QString nombreDestino =
      ext.isEmpty() ? (loc.cod + QStringLiteral(".jpg"))
                    : (loc.cod + QLatin1Char('.') + ext);
  const int oldMediaId =
      (loc.online.wcMediaId > 0) ? loc.online.wcMediaId : fila.web.wcImageId;

  m_wcClient->subirImagenWp(
      loc.rutaFotoLocal, nombreDestino,
      [self, loc, oldMediaId, enviarProducto](const WooCommerceRespuesta &upResp) {
        if (!self)
          return;
        if (!upResp.ok) {
          self->m_artMensajesError
              << tr("%1 (foto): %2").arg(loc.cod, upResp.error);
          enviarProducto(AccionImagenWoo::NoTocar, 0, false, 0, QString(), 0,
                         false, false);
          return;
        }
        const int nuevoMediaId = upResp.json.object().value("id").toInt();
        if (nuevoMediaId <= 0) {
          self->m_artMensajesError
              << tr("%1 (foto): WordPress no devolvió un ID de medio válido.")
                     .arg(loc.cod);
          enviarProducto(AccionImagenWoo::NoTocar, 0, false, 0, QString(), 0,
                         false, false);
          return;
        }
        const int eliminarLuego =
            (oldMediaId > 0 && oldMediaId != nuevoMediaId) ? oldMediaId : 0;
        enviarProducto(AccionImagenWoo::AsignarMediaId, nuevoMediaId, true,
                       nuevoMediaId, loc.hashFotoLocal, eliminarLuego, true,
                       false);
      });
}

// ── Pestaña 3: Pedidos Online ──

void DialogWooCommerce::on_pushButtonRefrescarPedidos_clicked() {
  cargarPedidosWeb();
}

void DialogWooCommerce::cargarPedidosWeb() {
  const WooCommerceConfig cfg = m_wcClient->configuracion();
  const bool puedePedidos =
      (conf && conf->esTiendaPrincipal()) || cfg.permitirPedidosTiendaSecundaria;
  if (!puedePedidos)
    return;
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
      estado, fechaDesdeIso, 1, 100,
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
        if (resp.totalPaginas > 1) {
          self->ui->labelMensajeEstado->setText(
              tr("⚠️ Mostrando los %1 primeros pedidos de %2 páginas.")
                  .arg(arr.size())
                  .arg(resp.totalPaginas));
        }
        self->m_pedidosWebJson.clear();
        self->m_pedidosWebJson.reserve(arr.size());

        QHash<int, QString> importados;
        if (conf) {
          importados = baseDatos::obtenerPedidosWebImportados(
              QSqlDatabase::database(conf->getConexionLocal()));
        }

        self->ui->tableWidgetPedidosWeb->setRowCount(arr.size());

        for (int i = 0; i < arr.size(); ++i) {
          const QJsonObject o = arr.at(i).toObject();
          self->m_pedidosWebJson.append(o);
          const int orderId = o.value("id").toInt();
          const QString num =
              o.value("number").toString(QString::number(orderId));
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
          itemNum->setData(Qt::UserRole, orderId);
          auto *itemArts = new QTableWidgetItem(QString::number(totalUnidades));
          itemArts->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
          auto *itemTotal = new QTableWidgetItem(totalStr);
          itemTotal->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);

          auto *itemTpv = new QTableWidgetItem();
          if (importados.contains(orderId)) {
            const QString tk = importados.value(orderId);
            itemTpv->setText(tk.isEmpty() ? tr("✅ Importado")
                                          : tr("✅ Ticket #%1").arg(tk));
            itemTpv->setBackground(QColor("#e8f5e9"));
          } else {
            itemTpv->setText(tr("⏳ Pendiente TPV"));
            itemTpv->setBackground(QColor("#fff8e1"));
          }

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
          self->ui->tableWidgetPedidosWeb->setItem(i, 7, itemTpv);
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

static QString formatearDireccionJson(const QJsonObject &addr) {
  const QString nom =
      (addr.value("first_name").toString() + QLatin1Char(' ') +
       addr.value("last_name").toString())
          .trimmed();
  const QString dir1 = addr.value("address_1").toString().trimmed();
  const QString dir2 = addr.value("address_2").toString().trimmed();
  const QString cpCity =
      (addr.value("postcode").toString() + QLatin1Char(' ') +
       addr.value("city").toString())
          .trimmed();
  const QString provPais =
      (addr.value("state").toString() + QStringLiteral(" ") +
       addr.value("country").toString())
          .trimmed();
  const QString tel = addr.value("phone").toString().trimmed();

  QStringList partes;
  if (!nom.isEmpty()) partes << nom;
  if (!dir1.isEmpty()) partes << dir1;
  if (!dir2.isEmpty()) partes << dir2;
  if (!cpCity.isEmpty()) partes << cpCity;
  if (!provPais.isEmpty()) partes << provPais;
  if (!tel.isEmpty()) partes << (QStringLiteral("Tel: ") + tel);
  return partes.join(QLatin1Char('\n'));
}

static int inferirIvaCercano(double base, double tax, int fallback = 21) {
  if (base <= 0.0)
    return fallback;
  const double pct = (tax / base) * 100.0;
  const int tipos[] = {0, 4, 5, 10, 21};
  int mejor = fallback;
  double minDiff = 999.0;
  for (int t : tipos) {
    const double d = qFabs(pct - t);
    if (d < minDiff) {
      minDiff = d;
      mejor = t;
    }
  }
  return mejor;
}

void DialogWooCommerce::on_pushButtonVerDetallePedido_clicked() {
  const int row = ui->tableWidgetPedidosWeb->currentRow();
  if (row < 0 || row >= m_pedidosWebJson.size()) {
    QMessageBox::information(this, tr("Detalle de pedido"),
                             tr("Selecciona primero un pedido de la tabla."));
    return;
  }

  const QJsonObject o = m_pedidosWebJson.at(row);
  const QString num =
      o.value("number").toString(QString::number(o.value("id").toInt()));
  const QString estadoTxt = traducirEstadoPedido(o.value("status").toString());
  const QString fecha = o.value("date_created").toString().left(16).replace('T', ' ');
  const QString pago = o.value("payment_method_title").toString();
  const QString nota = o.value("customer_note").toString().trimmed();

  const QJsonObject billing = o.value("billing").toObject();
  const QJsonObject shipping = o.value("shipping").toObject();
  const QString dirFact = formatearDireccionJson(billing);
  const QString dirEnv = formatearDireccionJson(shipping);

  QString texto;
  texto += tr("Pedido #%1 — %2\nFecha: %3\nMétodo de pago: %4\n")
               .arg(num, estadoTxt, fecha, pago);
  texto += tr("\nFacturación:\n%1\nEmail: %2\n")
               .arg(dirFact.isEmpty() ? tr("(sin dirección)") : dirFact,
                    billing.value("email").toString());
  if (!dirEnv.isEmpty()) {
    texto += tr("\nEnvío:\n%1\n").arg(dirEnv);
  }

  texto += tr("\nArtículos:\n");
  const QJsonArray items = o.value("line_items").toArray();
  for (const QJsonValue &iv : items) {
    const QJsonObject it = iv.toObject();
    const double totalLin =
        it.value("total").toString().toDouble() +
        it.value("total_tax").toString().toDouble();
    texto += QStringLiteral("  • %1 x %2 (%3) — %4 €\n")
                 .arg(it.value("quantity").toInt())
                 .arg(it.value("name").toString(),
                      it.value("sku").toString().isEmpty()
                          ? QStringLiteral("sin SKU")
                          : it.value("sku").toString())
                 .arg(totalLin, 0, 'f', 2);
  }

  const QJsonArray ships = o.value("shipping_lines").toArray();
  for (const QJsonValue &sv : ships) {
    const QJsonObject sh = sv.toObject();
    const double tot = sh.value("total").toString().toDouble() +
                       sh.value("total_tax").toString().toDouble();
    if (tot > 0.0) {
      texto += QStringLiteral("  • Envío (%1) — %2 €\n")
                   .arg(sh.value("method_title").toString())
                   .arg(tot, 0, 'f', 2);
    }
  }

  texto += tr("\nTOTAL WEB: %1 €").arg(o.value("total").toString());
  if (!nota.isEmpty()) {
    texto += tr("\n\nNota del cliente:\n%1").arg(nota);
  }

  QMessageBox::information(this, tr("Pedido Web #%1").arg(num), texto);
}

int DialogWooCommerce::resolverOCrearClienteDesdePedido(
    const QJsonObject &orderObj, QString *envioTextoOut) {
  const QJsonObject billing = orderObj.value("billing").toObject();
  const QJsonObject shipping = orderObj.value("shipping").toObject();
  if (envioTextoOut) {
    const QString env = formatearDireccionJson(shipping);
    *envioTextoOut = env.isEmpty() ? formatearDireccionJson(billing) : env;
  }

  if (!conf)
    return 1;
  QSqlDatabase db = QSqlDatabase::database(conf->getConexionLocal());
  if (!db.isValid() || !db.isOpen())
    return 1;

  const int wcCustId = orderObj.value("customer_id").toInt();
  const QString email = billing.value("email").toString().trimmed();
  const QString telNorm = normalizarTelefono(billing.value("phone").toString());

  // 1. Buscar por wc_customer_id
  if (wcCustId > 0) {
    QSqlQuery q(db);
    q.prepare("SELECT idCliente FROM clientes WHERE wc_customer_id = ? LIMIT 1");
    q.addBindValue(wcCustId);
    if (q.exec() && q.next())
      return q.value(0).toInt();
  }

  auto enlazarSiProcede = [&db, wcCustId](int idCli) -> int {
    if (idCli > 1 && wcCustId > 0) {
      QSqlQuery qLink(db);
      qLink.prepare("UPDATE clientes SET wc_customer_id = ?, origen_web = 1 "
                    "WHERE idCliente = ? AND (wc_customer_id IS NULL OR wc_customer_id = 0)");
      qLink.addBindValue(wcCustId);
      qLink.addBindValue(idCli);
      qLink.exec();
    }
    return idCli;
  };

  // 2. Buscar por email (insensible a mayúsculas)
  if (!email.isEmpty()) {
    QSqlQuery q(db);
    q.prepare("SELECT idCliente FROM clientes WHERE LOWER(TRIM(mail)) = LOWER(?) LIMIT 1");
    q.addBindValue(email);
    if (q.exec() && q.next())
      return enlazarSiProcede(q.value(0).toInt());
  }

  // 3. Buscar por teléfono normalizado
  if (telNorm.length() >= 7) {
    QSqlQuery q(db);
    if (q.exec("SELECT idCliente, telefono, telefono2 FROM clientes")) {
      while (q.next()) {
        if (normalizarTelefono(q.value(1).toString()) == telNorm ||
            normalizarTelefono(q.value(2).toString()) == telNorm) {
          return enlazarSiProcede(q.value(0).toInt());
        }
      }
    }
  }

  // 4. Si no existe y hay nombre o email en billing, crear el cliente en `clientes`
  const QString nombre = billing.value("first_name").toString().trimmed();
  const QString apellidos = billing.value("last_name").toString().trimmed();
  if (nombre.isEmpty() && apellidos.isEmpty() && email.isEmpty())
    return 1;

  QString nif;
  const QJsonArray meta = orderObj.value("meta_data").toArray();
  for (const QJsonValue &mv : meta) {
    const QJsonObject mo = mv.toObject();
    const QString k = mo.value("key").toString().toLower();
    if (k == QLatin1String("_billing_nif") || k == QLatin1String("_billing_dni") ||
        k == QLatin1String("_billing_cif") || k == QLatin1String("nif") ||
        k == QLatin1String("vat_number")) {
      nif = mo.value("value").toString().trimmed();
      if (!nif.isEmpty())
        break;
    }
  }

  // Generar siguiente idCliente libre
  int nuevoId = 2;
  QSqlQuery qMax(db);
  if (qMax.exec("SELECT COALESCE(MAX(idCliente), 1) + 1 FROM clientes") &&
      qMax.next()) {
    nuevoId = qMax.value(0).toInt();
  }

  QStringList datos;
  datos << QString::number(nuevoId)
        << recortar(nombre.isEmpty() ? email.section('@', 0, 0) : nombre, 60)
        << recortar(apellidos, 100)
        << recortar(billing.value("address_1").toString(), 150)
        << recortar(billing.value("postcode").toString(), 10)
        << recortar(billing.value("city").toString(), 60)
        << recortar(billing.value("state").toString(), 60)
        << recortar(nif, 20)
        << recortar(billing.value("phone").toString(), 25)
        << QString()
        << recortar(email, 100)
        << QStringLiteral("0.00")
        << QDate::currentDate().toString(QStringLiteral("yyyy-MM-dd"))
        << tr("Cliente creado automáticamente desde pedido web #%1.")
               .arg(orderObj.value("number").toString());

  DatosOnlineCliente online;
  const QString pais = billing.value("country").toString().trimmed().toUpper().left(2);
  online.pais = pais.isEmpty() ? QStringLiteral("ES") : pais;
  online.origenWeb = true;
  online.wcCustomerId = wcCustId;

  const QString shNom =
      (shipping.value("first_name").toString() + QLatin1Char(' ') +
       shipping.value("last_name").toString())
          .trimmed();
  online.envioNombre = recortar(shNom, 100);
  online.envioDireccion = recortar(shipping.value("address_1").toString(), 150);
  online.envioCp = recortar(shipping.value("postcode").toString(), 10);
  online.envioLocalidad = recortar(shipping.value("city").toString(), 60);
  online.envioProvincia = recortar(shipping.value("state").toString(), 60);
  const QString shPais = shipping.value("country").toString().trimmed().toUpper().left(2);
  online.envioPais = shPais.isEmpty() ? QString() : shPais;
  online.envioTelefono = recortar(shipping.value("phone").toString(), 25);

  baseDatos bd;
  if (bd.crearCliente(db, datos, &online)) {
    QSqlQuery qOrig(db);
    qOrig.prepare("UPDATE clientes SET id_tienda_origen = 0 WHERE idCliente = ?");
    qOrig.addBindValue(nuevoId);
    qOrig.exec();
    if (auto *sm = SyncManager::instance()) {
      sm->sincronizar();
    }
    return nuevoId;
  }
  return 1;
}

PedidoOnlineParaTpv DialogWooCommerce::construirPedidoParaTpv(
    const QJsonObject &orderObj, int idCliente,
    const QString &envioTexto) const {
  PedidoOnlineParaTpv ped;
  ped.wcOrderId = orderObj.value("id").toInt();
  ped.wcOrderNumber =
      orderObj.value("number").toString(QString::number(ped.wcOrderId));
  ped.idCliente = qMax(1, idCliente);

  const QJsonObject billing = orderObj.value("billing").toObject();
  ped.nombreClienteResumen =
      (billing.value("first_name").toString() + QLatin1Char(' ') +
       billing.value("last_name").toString())
          .trimmed();
  if (ped.nombreClienteResumen.isEmpty())
    ped.nombreClienteResumen = billing.value("email").toString().trimmed();

  const QDateTime dt = QDateTime::fromString(
      orderObj.value("date_created").toString(), Qt::ISODate);
  ped.fechaPedido = dt.isValid() ? dt.date().toString(QStringLiteral("yyyy-MM-dd"))
                                 : QDate::currentDate().toString(QStringLiteral("yyyy-MM-dd"));
  ped.totalWeb = orderObj.value("total").toString().toDouble();
  ped.metodoPagoWeb = orderObj.value("payment_method_title").toString().trimmed();
  ped.envioTexto = envioTexto.trimmed();

  QSqlDatabase db = conf ? QSqlDatabase::database(conf->getConexionLocal())
                         : QSqlDatabase();
  baseDatos bd;

  // 1. Líneas de productos
  const QJsonArray items = orderObj.value("line_items").toArray();
  for (const QJsonValue &iv : items) {
    const QJsonObject it = iv.toObject();
    const QString sku = it.value("sku").toString().trimmed();
    QString codLocal = QStringLiteral("0");
    int ivaLocal = 21;

    if (!sku.isEmpty() && db.isValid() && db.isOpen()) {
      QSqlQuery qArt(db);
      qArt.prepare("SELECT cod, iva FROM articulos WHERE cod = ? LIMIT 1");
      qArt.addBindValue(sku);
      if (qArt.exec() && qArt.next()) {
        codLocal = qArt.value(0).toString().trimmed();
        ivaLocal = qArt.value(1).toInt();
      } else {
        const QString desdeAux =
            bd.codigoDesdeAux(conf->getConexionLocal(), sku);
        if (!desdeAux.isEmpty()) {
          codLocal = desdeAux;
          QSqlQuery qIva(db);
          qIva.prepare("SELECT iva FROM articulos WHERE cod = ? LIMIT 1");
          qIva.addBindValue(desdeAux);
          if (qIva.exec() && qIva.next())
            ivaLocal = qIva.value(0).toInt();
        }
      }
    }

    const int qty = qMax(1, it.value("quantity").toInt());
    const double baseLin = it.value("total").toString().toDouble();
    const double taxLin = it.value("total_tax").toString().toDouble();
    const double totalLin = baseLin + taxLin;

    LineaPedidoOnlineTpv l;
    l.cod = recortar(codLocal, 13);
    l.descripcion = recortar(it.value("name").toString(), 50);
    l.cantidad = qty;
    l.totalLinea = totalLin;
    l.precioUnitarioConIva = totalLin / qty;
    l.iva = (taxLin > 0.0 || baseLin > 0.0)
                ? inferirIvaCercano(baseLin, taxLin, ivaLocal)
                : ivaLocal;
    ped.lineas.append(l);
  }

  // 2. Gastos de envío (recortados a CHAR(50) para coincidir con lineasticket_tmp/lineasticket)
  bool envioAnadido = false;
  const QJsonArray ships = orderObj.value("shipping_lines").toArray();
  for (const QJsonValue &sv : ships) {
    const QJsonObject sh = sv.toObject();
    const double baseSh = sh.value("total").toString().toDouble();
    const double taxSh = sh.value("total_tax").toString().toDouble();
    const double totSh = baseSh + taxSh;
    if (totSh > 0.0) {
      const QString metodoSh = sh.value("method_title").toString().trimmed();
      const QString descSh = metodoSh.isEmpty()
                                 ? tr("Gastos de envío")
                                 : tr("Envío: %1").arg(metodoSh);
      LineaPedidoOnlineTpv l;
      l.cod = QStringLiteral("0");
      l.descripcion = recortar(descSh, 50);
      l.cantidad = 1;
      l.totalLinea = totSh;
      l.precioUnitarioConIva = totSh;
      l.iva = inferirIvaCercano(baseSh, taxSh, 21);
      ped.lineas.append(l);
      envioAnadido = true;
    }
  }
  // Respaldo: si shipping_lines no incluyó importe pero el pedido trae shipping_total/shipping_tax
  if (!envioAnadido) {
    const double baseShGlobal = orderObj.value("shipping_total").toString().toDouble();
    const double taxShGlobal = orderObj.value("shipping_tax").toString().toDouble();
    const double totShGlobal = baseShGlobal + taxShGlobal;
    if (totShGlobal > 0.0) {
      LineaPedidoOnlineTpv l;
      l.cod = QStringLiteral("0");
      l.descripcion = recortar(tr("Gastos de envío"), 50);
      l.cantidad = 1;
      l.totalLinea = totShGlobal;
      l.precioUnitarioConIva = totShGlobal;
      l.iva = inferirIvaCercano(baseShGlobal, taxShGlobal, 21);
      ped.lineas.append(l);
    }
  }

  // 3. Comisiones / recargos adicionales (fee_lines)
  const QJsonArray fees = orderObj.value("fee_lines").toArray();
  for (const QJsonValue &fv : fees) {
    const QJsonObject fe = fv.toObject();
    const double baseFe = fe.value("total").toString().toDouble();
    const double taxFe = fe.value("total_tax").toString().toDouble();
    const double totFe = baseFe + taxFe;
    if (qFabs(totFe) > 0.001) {
      LineaPedidoOnlineTpv l;
      l.cod = QStringLiteral("0");
      l.descripcion = recortar(fe.value("name").toString(), 50);
      l.cantidad = 1;
      l.totalLinea = totFe;
      l.precioUnitarioConIva = totFe;
      l.iva = inferirIvaCercano(qFabs(baseFe), qFabs(taxFe), 21);
      ped.lineas.append(l);
    }
  }

  return ped;
}

void DialogWooCommerce::on_pushButtonPasarPedidoTpv_clicked() {
  const WooCommerceConfig cfg = m_wcClient->configuracion();
  if (!((conf && conf->esTiendaPrincipal()) || cfg.permitirPedidosTiendaSecundaria))
    return;
  const int row = ui->tableWidgetPedidosWeb->currentRow();
  if (row < 0 || row >= m_pedidosWebJson.size()) {
    QMessageBox::information(this, tr("Pasar pedido al TPV"),
                             tr("Selecciona primero un pedido de la tabla."));
    return;
  }

  const QJsonObject orderObj = m_pedidosWebJson.at(row);
  const int orderId = orderObj.value("id").toInt();
  const QString orderNum =
      orderObj.value("number").toString(QString::number(orderId));

  if (conf) {
    QString tkPrev;
    if (baseDatos::pedidoWebYaImportado(
            QSqlDatabase::database(conf->getConexionLocal()), orderId,
            &tkPrev)) {
      QMessageBox::warning(
          this, tr("Pedido ya importado"),
          tr("El pedido web #%1 ya fue pasado al TPV (Ticket #%2).\n"
             "No se permite duplicar la factura.")
              .arg(orderNum, tkPrev.isEmpty() ? QStringLiteral("?") : tkPrev));
      return;
    }
  }

  QString envioTexto;
  const int idCliente = resolverOCrearClienteDesdePedido(orderObj, &envioTexto);
  const PedidoOnlineParaTpv ped =
      construirPedidoParaTpv(orderObj, idCliente, envioTexto);
  if (ped.lineas.isEmpty()) {
    QMessageBox::warning(this, tr("Pedido vacío"),
                         tr("El pedido web #%1 no contiene artículos para pasar al TPV.")
                             .arg(orderNum));
    return;
  }

  emit pedidoOnlineSolicitadoParaTpv(ped);
  accept();
}

void DialogWooCommerce::on_pushButtonMarcarCompletadoWeb_clicked() {
  const WooCommerceConfig cfg = m_wcClient->configuracion();
  if (!((conf && conf->esTiendaPrincipal()) || cfg.permitirPedidosTiendaSecundaria))
    return;
  const int row = ui->tableWidgetPedidosWeb->currentRow();
  if (row < 0 || row >= m_pedidosWebJson.size()) {
    QMessageBox::information(this, tr("Marcar Completado"),
                             tr("Selecciona primero un pedido de la tabla."));
    return;
  }

  const QJsonObject o = m_pedidosWebJson.at(row);
  const int orderId = o.value("id").toInt();
  const QString orderNum =
      o.value("number").toString(QString::number(orderId));
  if (orderId <= 0)
    return;

  if (QMessageBox::question(
          this, tr("Confirmar cambio de estado"),
          tr("¿Deseas marcar el pedido web #%1 como COMPLETADO en WooCommerce?")
              .arg(orderNum),
          QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes) {
    return;
  }

  ui->pushButtonMarcarCompletadoWeb->setEnabled(false);
  ui->labelMensajeEstado->setText(
      tr("Actualizando pedido #%1 a Completado...").arg(orderNum));
  QPointer<DialogWooCommerce> self(this);
  m_wcClient->actualizarEstadoPedido(
      orderId, QStringLiteral("completed"),
      [self, orderNum](const WooCommerceRespuesta &resp) {
        if (!self)
          return;
        self->ui->pushButtonMarcarCompletadoWeb->setEnabled(true);
        if (!resp.ok) {
          QMessageBox::warning(self, tr("Error WooCommerce"), resp.error);
          self->ui->labelMensajeEstado->setText(
              tr("Error actualizando pedido #%1: %2").arg(orderNum, resp.error));
          return;
        }
        self->ui->labelMensajeEstado->setText(
            tr("Pedido #%1 marcado como Completado en WooCommerce.").arg(orderNum));
        self->cargarPedidosWeb();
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

  // Usar checkboxes marcados o, si no hay ninguno, las filas seleccionadas en la tabla
  QVector<int> elegidos;
  for (int i = 0; i < m_filasClientes.size(); ++i) {
    if (m_filasClientes[i].seleccionado)
      elegidos.append(i);
  }
  if (elegidos.isEmpty() && ui->tableWidgetClientesSync->selectionModel()) {
    const QModelIndexList filasSel =
        ui->tableWidgetClientesSync->selectionModel()->selectedRows();
    for (const QModelIndex &midx : filasSel) {
      QTableWidgetItem *item = ui->tableWidgetClientesSync->item(midx.row(), 0);
      if (!item)
        continue;
      const int idx = item->data(Qt::UserRole).toInt();
      if (idx >= 0 && idx < m_filasClientes.size() && !elegidos.contains(idx)) {
        elegidos.append(idx);
      }
    }
  }

  int nNuevos = 0, nActualizar = 0;
  QVector<int> indices;
  for (int i : elegidos) {
    const auto &f = m_filasClientes[i];
    if (!f.tieneWeb)
      continue;
    if (!f.tieneLocal) {
      ++nNuevos;
      indices.append(i);
    } else {
      // Incluye CoincideSinEnlazarODiferencias y EnlazadoAlDia (permite forzar actualización)
      ++nActualizar;
      indices.append(i);
    }
  }

  if (indices.isEmpty()) {
    QMessageBox::information(
        this, tr("Sin selección"),
        tr("Marca o selecciona al menos un cliente que exista en WooCommerce para importar o actualizar."));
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

  if (creados > 0 || actualizados > 0) {
    if (auto *sm = SyncManager::instance()) {
      sm->sincronizar();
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
  return WooCommerceClient::construirPayloadCliente(
      loc.idCliente, loc.nombre, loc.apellidos, loc.direccion, loc.cp,
      loc.localidad, loc.provincia, loc.nif, loc.telefono, loc.mail,
      loc.descuento, loc.online, cfg);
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

  // Usar checkboxes marcados o, si no hay ninguno, las filas seleccionadas en la tabla
  QVector<int> elegidos;
  for (int i = 0; i < m_filasClientes.size(); ++i) {
    if (m_filasClientes[i].seleccionado)
      elegidos.append(i);
  }
  if (elegidos.isEmpty() && ui->tableWidgetClientesSync->selectionModel()) {
    const QModelIndexList filasSel =
        ui->tableWidgetClientesSync->selectionModel()->selectedRows();
    for (const QModelIndex &midx : filasSel) {
      QTableWidgetItem *item = ui->tableWidgetClientesSync->item(midx.row(), 0);
      if (!item)
        continue;
      const int idx = item->data(Qt::UserRole).toInt();
      if (idx >= 0 && idx < m_filasClientes.size() && !elegidos.contains(idx)) {
        elegidos.append(idx);
      }
    }
  }

  int nCrear = 0, nActualizar = 0;
  m_colaSubidaIndices.clear();
  for (int i : elegidos) {
    const auto &f = m_filasClientes[i];
    if (!f.tieneLocal || !esEmailValido(f.local.mail))
      continue;
    if (!f.tieneWeb) {
      ++nCrear;
      m_colaSubidaIndices.append(i);
    } else {
      // Incluye CoincideSinEnlazarODiferencias y EnlazadoAlDia (permite forzar actualización)
      ++nActualizar;
      m_colaSubidaIndices.append(i);
    }
  }

  if (m_colaSubidaIndices.isEmpty()) {
    QMessageBox::information(
        this, tr("Sin selección"),
        tr("Marca o selecciona al menos un cliente con email válido para subir o actualizar en WooCommerce."));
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
    QPointer<DialogWooCommerce> selfFin(this);
    QMessageBox::information(this, tr("Subida TPV → Web"), resumen);
    if (!selfFin)
      return;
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

QString DialogWooCommerce::textoEstadoSyncArticulo(EstadoSyncArticulo estado) {
  switch (estado) {
  case EstadoSyncArticulo::SoloLocal:
    return tr("Solo local");
  case EstadoSyncArticulo::NuevoParaPublicar:
    return tr("Nuevo");
  case EstadoSyncArticulo::ActualizarEnWeb:
    return tr("Actualizar");
  case EstadoSyncArticulo::PasarABorrador:
    return tr("A borrador");
  case EstadoSyncArticulo::EnlazadoAlDia:
    return tr("Al día");
  }
  return QString();
}

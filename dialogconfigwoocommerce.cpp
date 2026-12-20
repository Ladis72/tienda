#include "dialogconfigwoocommerce.h"
#include "ui_dialogconfigwoocommerce.h"
#include "configuracion.h"
#include "dialogwoocommerce.h"

#include <QMessageBox>
#include <QPointer>

extern Configuracion *conf;

DialogConfigWooCommerce::DialogConfigWooCommerce(QWidget *parent,
                                                 bool mostrarBotonPanel)
    : QDialog(parent),
      ui(new Ui::DialogConfigWooCommerce),
      m_wcClient(new WooCommerceClient(this)) {
  ui->setupUi(this);
  ui->pushButtonAbrirPanelTienda->setVisible(mostrarBotonPanel);

  // Códigos internos para los combos de selección
  ui->comboBoxModoApi->setItemData(0, QStringLiteral("auto"));
  ui->comboBoxModoApi->setItemData(1, QStringLiteral("wp_json"));
  ui->comboBoxModoApi->setItemData(2, QStringLiteral("rest_route"));

  ui->comboBoxOrigenStock->setItemData(0, QStringLiteral("tienda_local"));
  ui->comboBoxOrigenStock->setItemData(1, QStringLiteral("nube_total"));

  ui->comboBoxEstadoPedidoDefecto->setItemData(0, QStringLiteral("processing"));
  ui->comboBoxEstadoPedidoDefecto->setItemData(1, QStringLiteral("pending"));
  ui->comboBoxEstadoPedidoDefecto->setItemData(2, QStringLiteral("on-hold"));
  ui->comboBoxEstadoPedidoDefecto->setItemData(3, QStringLiteral("any"));

  m_esAdmin =
      (conf && conf->permisos() && conf->permisos()->tiene("config_woocommerce"));
  cargarEnFormulario(WooCommerceClient::cargarConfiguracion());
  aplicarPermisos();
}

DialogConfigWooCommerce::~DialogConfigWooCommerce() {
  delete ui;
}

void DialogConfigWooCommerce::cargarEnFormulario(const WooCommerceConfig &cfg) {
  // ── Conexión API ──
  ui->checkBoxHabilitado->setChecked(cfg.habilitado);
  ui->lineEditUrlTienda->setText(cfg.urlTienda);
  const int idxModo = ui->comboBoxModoApi->findData(cfg.modoApi);
  ui->comboBoxModoApi->setCurrentIndex(idxModo >= 0 ? idxModo : 0);
  ui->lineEditConsumerKey->setText(cfg.consumerKey);
  ui->lineEditConsumerSecret->setText(cfg.consumerSecret);
  ui->spinBoxTimeout->setValue(qBound(5, cfg.timeoutSegundos, 120));
  ui->checkBoxAuthEnQuery->setChecked(cfg.authEnQuery);

  // ── Sincronización y Catálogo ──
  ui->checkBoxSoloPuestoPrincipal->setChecked(cfg.soloPuestoPrincipal);
  ui->checkBoxSyncAutoAlGuardar->setChecked(cfg.syncAutoAlGuardar);
  const int idxStock = ui->comboBoxOrigenStock->findData(cfg.origenStock);
  ui->comboBoxOrigenStock->setCurrentIndex(idxStock >= 0 ? idxStock : 0);
  ui->checkBoxPreciosConIva->setChecked(cfg.preciosConIva);
  ui->checkBoxOcultarSiNoDisponible->setChecked(cfg.ocultarSiNoDisponible);
  ui->spinBoxIntervaloSync->setValue(qBound(0, cfg.intervaloSyncMinutos, 1440));
  ui->lineEditWpUsuario->setText(cfg.wpUsuario);
  ui->lineEditWpAppPassword->setText(cfg.wpAppPassword);

  // ── Clientes y Pedidos ──
  ui->checkBoxSyncClientesBidireccional->setChecked(cfg.syncClientesBidireccional);
  ui->checkBoxGuardarMetaClientes->setChecked(cfg.guardarMetaClientes);
  ui->checkBoxConservarDescuentoLocal->setChecked(cfg.conservarDescuentoLocal);
  ui->lineEditPaisDefecto->setText(cfg.paisDefecto.isEmpty() ? QStringLiteral("ES") : cfg.paisDefecto);
  ui->checkBoxNotificarPedidosNuevos->setChecked(cfg.notificarPedidosNuevos);
  ui->checkBoxDescontarStockAlImportar->setChecked(cfg.descontarStockAlImportar);
  ui->checkBoxPermitirPedidosSecundaria->setChecked(cfg.permitirPedidosTiendaSecundaria);
  const bool esPrincipal = (conf && conf->esTiendaPrincipal());
  ui->labelInfoTiendaPrincipalPedidos->setText(
      esPrincipal
          ? tr("Estado de esta tienda: Tienda Principal (master = 1). Tiene acceso automático a los pedidos online.")
          : tr("Estado de esta tienda: Tienda secundaria (master = 0). Solo verá y gestionará pedidos online si marcas la casilla superior."));
  const int idxEstado = ui->comboBoxEstadoPedidoDefecto->findData(cfg.estadoPedidoDefecto);
  ui->comboBoxEstadoPedidoDefecto->setCurrentIndex(idxEstado >= 0 ? idxEstado : 0);
}

WooCommerceConfig DialogConfigWooCommerce::recogerDeFormulario() const {
  WooCommerceConfig cfg;
  // ── Conexión API ──
  cfg.habilitado = ui->checkBoxHabilitado->isChecked();
  cfg.urlTienda = ui->lineEditUrlTienda->text().trimmed();
  const QString modo = ui->comboBoxModoApi->currentData().toString().trimmed();
  cfg.modoApi = modo.isEmpty() ? QStringLiteral("auto") : modo;
  cfg.consumerKey = ui->lineEditConsumerKey->text().trimmed();
  cfg.consumerSecret = ui->lineEditConsumerSecret->text().trimmed();
  cfg.timeoutSegundos = ui->spinBoxTimeout->value();
  cfg.authEnQuery = ui->checkBoxAuthEnQuery->isChecked();

  // ── Sincronización y Catálogo ──
  cfg.soloPuestoPrincipal = ui->checkBoxSoloPuestoPrincipal->isChecked();
  cfg.syncAutoAlGuardar = ui->checkBoxSyncAutoAlGuardar->isChecked();
  const QString stock = ui->comboBoxOrigenStock->currentData().toString().trimmed();
  cfg.origenStock = stock.isEmpty() ? QStringLiteral("tienda_local") : stock;
  cfg.preciosConIva = ui->checkBoxPreciosConIva->isChecked();
  cfg.ocultarSiNoDisponible = ui->checkBoxOcultarSiNoDisponible->isChecked();
  cfg.intervaloSyncMinutos = ui->spinBoxIntervaloSync->value();
  cfg.wpUsuario = ui->lineEditWpUsuario->text().trimmed();
  cfg.wpAppPassword = ui->lineEditWpAppPassword->text().trimmed();

  // ── Clientes y Pedidos ──
  cfg.syncClientesBidireccional = ui->checkBoxSyncClientesBidireccional->isChecked();
  cfg.guardarMetaClientes = ui->checkBoxGuardarMetaClientes->isChecked();
  cfg.conservarDescuentoLocal = ui->checkBoxConservarDescuentoLocal->isChecked();
  const QString pais = ui->lineEditPaisDefecto->text().trimmed().toUpper().left(2);
  cfg.paisDefecto = pais.isEmpty() ? QStringLiteral("ES") : pais;
  cfg.notificarPedidosNuevos = ui->checkBoxNotificarPedidosNuevos->isChecked();
  cfg.descontarStockAlImportar = ui->checkBoxDescontarStockAlImportar->isChecked();
  cfg.permitirPedidosTiendaSecundaria = ui->checkBoxPermitirPedidosSecundaria->isChecked();
  const QString estado = ui->comboBoxEstadoPedidoDefecto->currentData().toString().trimmed();
  cfg.estadoPedidoDefecto = estado.isEmpty() ? QStringLiteral("processing") : estado;

  return cfg;
}

void DialogConfigWooCommerce::aplicarPermisos() {
  ui->tabConexion->setEnabled(m_esAdmin);
  ui->tabCatalogoSync->setEnabled(m_esAdmin);
  ui->tabClientesPedidos->setEnabled(m_esAdmin);
  ui->pushButtonGuardar->setEnabled(m_esAdmin);
  ui->checkBoxMostrarClaves->setEnabled(m_esAdmin);
  ui->pushButtonProbarWpMedia->setEnabled(m_esAdmin);
  const bool tieneOnline =
      (conf && conf->permisos() && conf->permisos()->tiene("tienda_online"));
  ui->pushButtonAbrirPanelTienda->setEnabled(tieneOnline);

  if (!m_esAdmin) {
    ui->lineEditConsumerKey->setEchoMode(QLineEdit::Password);
    ui->lineEditConsumerSecret->setEchoMode(QLineEdit::Password);
    ui->lineEditWpAppPassword->setEchoMode(QLineEdit::Password);
    ui->labelEstadoConexion->setText(
        tr("🔒 La configuración de WooCommerce está reservada a Administradores."));
  }
}

void DialogConfigWooCommerce::on_checkBoxMostrarClaves_toggled(bool checked) {
  if (!m_esAdmin)
    return;
  const QLineEdit::EchoMode mode =
      checked ? QLineEdit::Normal : QLineEdit::PasswordEchoOnEdit;
  ui->lineEditConsumerKey->setEchoMode(mode);
  ui->lineEditConsumerSecret->setEchoMode(mode);
  ui->lineEditWpAppPassword->setEchoMode(mode);
}

void DialogConfigWooCommerce::on_pushButtonProbarConexion_clicked() {
  const WooCommerceConfig cfg = recogerDeFormulario();
  if (!cfg.tieneCredenciales()) {
    ui->labelEstadoConexion->setText(
        tr("⚠️ Introduce la URL, la Consumer Key y la Consumer Secret antes de probar."));
    return;
  }

  ui->pushButtonProbarConexion->setEnabled(false);
  ui->labelEstadoConexion->setText(
      tr("Comprobando conexión con %1...").arg(cfg.urlTienda));

  m_wcClient->setConfiguracion(cfg);
  QPointer<DialogConfigWooCommerce> self(this);
  m_wcClient->probarConexion([self](const WooCommerceRespuesta &resp) {
    if (!self)
      return;
    self->ui->pushButtonProbarConexion->setEnabled(self->m_esAdmin);

    if (resp.ok) {
      QString detalle = tr("✅ Conexión correcta mediante %1").arg(resp.rutaApiUsada);
      if (resp.totalItems >= 0) {
        detalle += tr(" (%1 producto(s) en la web)").arg(resp.totalItems);
      }
      detalle += QLatin1Char('.');
      self->ui->labelEstadoConexion->setText(detalle);
    } else {
      self->ui->labelEstadoConexion->setText(tr("❌ Error: %1").arg(resp.error));
    }
  });
}

void DialogConfigWooCommerce::on_pushButtonProbarWpMedia_clicked() {
  const WooCommerceConfig cfg = recogerDeFormulario();
  if (!cfg.tieneCredencialesWpMedia()) {
    ui->labelEstadoWpMedia->setText(
        tr("⚠️ Introduce la URL, el Usuario WordPress y la Contraseña de aplicación antes de probar."));
    return;
  }

  ui->pushButtonProbarWpMedia->setEnabled(false);
  ui->labelEstadoWpMedia->setText(tr("Comprobando acceso a Medios WordPress..."));

  m_wcClient->setConfiguracion(cfg);
  QPointer<DialogConfigWooCommerce> self(this);
  m_wcClient->probarConexionWpMedia([self](const WooCommerceRespuesta &resp) {
    if (!self)
      return;
    self->ui->pushButtonProbarWpMedia->setEnabled(self->m_esAdmin);

    if (resp.ok) {
      const QJsonObject obj = resp.json.object();
      QString usuario = obj.value(QStringLiteral("name")).toString().trimmed();
      if (usuario.isEmpty()) {
        usuario = obj.value(QStringLiteral("slug")).toString().trimmed();
      }
      if (usuario.isEmpty()) {
        usuario = self->ui->lineEditWpUsuario->text().trimmed();
      }
      self->ui->labelEstadoWpMedia->setText(
          tr("✅ Medios WordPress OK (usuario: %1, ruta: %2).")
              .arg(usuario, resp.rutaApiUsada));
    } else {
      self->ui->labelEstadoWpMedia->setText(tr("❌ Error: %1").arg(resp.error));
    }
  });
}

void DialogConfigWooCommerce::on_pushButtonAbrirPanelTienda_clicked() {
  if (m_esAdmin) {
    const auto resp = QMessageBox::question(
        this, tr("Abrir Panel Tienda Online"),
        tr("¿Deseas guardar la configuración actual antes de abrir el panel de Tienda Online?"),
        QMessageBox::Yes | QMessageBox::No | QMessageBox::Cancel,
        QMessageBox::Yes);
    if (resp == QMessageBox::Cancel)
      return;
    if (resp == QMessageBox::Yes) {
      WooCommerceClient::guardarConfiguracion(recogerDeFormulario());
    }
  }
  DialogWooCommerce dlg(this);
  dlg.seleccionarPestanaClientes();
  connect(&dlg, &DialogWooCommerce::pedidoOnlineSolicitadoParaTpv, this,
          [this](const PedidoOnlineParaTpv &pedido) {
            emit pedidoOnlineSolicitadoParaTpv(pedido);
            accept();
          });
  dlg.exec();
}

void DialogConfigWooCommerce::on_pushButtonGuardar_clicked() {
  if (!m_esAdmin) {
    reject();
    return;
  }
  WooCommerceClient::guardarConfiguracion(recogerDeFormulario());
  accept();
}

void DialogConfigWooCommerce::on_pushButtonCancelar_clicked() {
  reject();
}

#ifndef DIALOGCONFIGWOOCOMMERCE_H
#define DIALOGCONFIGWOOCOMMERCE_H

#include <QDialog>
#include "woocommerceclient.h"

namespace Ui {
class DialogConfigWooCommerce;
}

/**
 * @brief Diálogo dedicado para centralizar toda la configuración de WooCommerce.
 *
 * Incluye tres pestañas:
 *  - Conexión API (URL, modo de enlaces permanentes, claves REST, timeout, prueba en vivo).
 *  - Sincronización y Catálogo (origen de stock, IVA, intervalo, borrador automático, medios WP).
 *  - Clientes y Pedidos (sincronización bidireccional, meta_data, descuento local, pedidos).
 */
class DialogConfigWooCommerce : public QDialog {
  Q_OBJECT

public:
  explicit DialogConfigWooCommerce(QWidget *parent = nullptr,
                                   bool mostrarBotonPanel = true);
  ~DialogConfigWooCommerce();

signals:
  void pedidoOnlineSolicitadoParaTpv(const PedidoOnlineParaTpv &pedido);

private slots:
  void on_pushButtonProbarConexion_clicked();
  void on_pushButtonProbarWpMedia_clicked();
  void on_pushButtonAbrirPanelTienda_clicked();
  void on_pushButtonGuardar_clicked();
  void on_pushButtonCancelar_clicked();
  void on_checkBoxMostrarClaves_toggled(bool checked);

private:
  /// @brief Rellena los controles del formulario a partir de la estructura WooCommerceConfig.
  void cargarEnFormulario(const WooCommerceConfig &cfg);

  /// @brief Recoge todos los parámetros configurados desde la interfaz.
  WooCommerceConfig recogerDeFormulario() const;

  /// @brief Aplica control de permisos (solo Administradores con rol 0 pueden editar/guardar).
  void aplicarPermisos();

  Ui::DialogConfigWooCommerce *ui;
  WooCommerceClient *m_wcClient;
  bool m_esAdmin = false;
};

#endif // DIALOGCONFIGWOOCOMMERCE_H

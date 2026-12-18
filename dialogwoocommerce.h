#ifndef DIALOGWOOCOMMERCE_H
#define DIALOGWOOCOMMERCE_H

#include <QDialog>
#include "woocommerceclient.h"

namespace Ui {
class DialogWooCommerce;
}

/**
 * @brief Panel integrado de consulta de la tienda online (WooCommerce).
 *
 * Permite:
 *  - Comprobar el estado de conexión con la API REST de WooCommerce.
 *  - Consultar el catálogo web paginado (solo lectura).
 *  - Revisar los artículos locales preparados para tienda online (tabla `articulos`).
 *  - Consultar los pedidos online filtrados por estado y fecha (solo lectura).
 */
class DialogWooCommerce : public QDialog {
  Q_OBJECT

public:
  explicit DialogWooCommerce(QWidget *parent = nullptr);
  ~DialogWooCommerce();

private slots:
  void on_pushButtonProbarConexion_clicked();
  void on_pushButtonConfigurar_clicked();
  void on_pushButtonRefrescarWeb_clicked();
  void on_pushButtonPrevWeb_clicked();
  void on_pushButtonNextWeb_clicked();
  void on_pushButtonRefrescarLocal_clicked();
  void on_pushButtonRefrescarPedidos_clicked();
  void on_pushButtonCerrar_clicked();

private:
  /// @brief Configura cabeceras y comportamiento visual de las tres tablas.
  void configurarTablas();

  /// @brief Recarga la configuración de tienda.ini y actualiza los textos de cabecera.
  void recargarConfiguracion(bool probarEnVivo);

  /// @brief Solicita la página indicada del catálogo web en WooCommerce.
  void cargarCatalogoWeb(int pagina);

  /// @brief Carga desde MariaDB local los artículos preparados para la web.
  void cargarArticulosLocales();

  /// @brief Solicita los pedidos online desde WooCommerce según los filtros activos.
  void cargarPedidosWeb();

  /// @brief Devuelve una etiqueta en español para un estado interno de pedido WooCommerce.
  static QString traducirEstadoPedido(const QString &estado);

  /// @brief Devuelve una etiqueta en español para el estado de un producto WooCommerce.
  static QString traducirEstadoProducto(const QString &estado);

  Ui::DialogWooCommerce *ui;
  WooCommerceClient *m_wcClient;
  int m_paginaWebActual = 1;
  int m_totalPaginasWeb = 1;
};

#endif // DIALOGWOOCOMMERCE_H

#ifndef DIALOGWOOCOMMERCE_H
#define DIALOGWOOCOMMERCE_H

#include <QDialog>
#include <QJsonObject>
#include <QVector>
#include "base_datos.h"
#include "woocommerceclient.h"

namespace Ui {
class DialogWooCommerce;
}

/**
 * @brief Panel integrado de consulta y sincronización de la tienda online (WooCommerce).
 *
 * Permite:
 *  - Comprobar el estado de conexión con la API REST de WooCommerce.
 *  - Consultar el catálogo web paginado (solo lectura).
 *  - Revisar los artículos locales preparados para tienda online (tabla `articulos`).
 *  - Consultar los pedidos online filtrados por estado y fecha (solo lectura).
 *  - Comparar y sincronizar clientes (Web ↔ TPV) con vista previa y selección manual.
 */
class DialogWooCommerce : public QDialog {
  Q_OBJECT

public:
  explicit DialogWooCommerce(QWidget *parent = nullptr);
  ~DialogWooCommerce();

  /// @brief Abre directamente la pestaña de sincronización de clientes.
  void seleccionarPestanaClientes();

private slots:
  void on_pushButtonProbarConexion_clicked();
  void on_pushButtonConfigurar_clicked();
  void on_pushButtonRefrescarWeb_clicked();
  void on_pushButtonPrevWeb_clicked();
  void on_pushButtonNextWeb_clicked();
  void on_pushButtonRefrescarLocal_clicked();
  void on_pushButtonRefrescarPedidos_clicked();
  void on_pushButtonCompararClientes_clicked();
  void on_pushButtonMarcarWebATpv_clicked();
  void on_pushButtonMarcarTpvAWeb_clicked();
  void on_pushButtonDesmarcarClientes_clicked();
  void on_pushButtonImportarClientes_clicked();
  void on_pushButtonSubirClientes_clicked();
  void on_pushButtonCerrar_clicked();

private:
  struct ClienteLocalRow {
    int idCliente = 0;
    QString nombre;
    QString apellidos;
    QString direccion;
    QString cp;
    QString localidad;
    QString provincia;
    QString nif;
    QString telefono;
    QString telefono2;
    QString mail;
    double descuento = 0.0;
    QString fechaAlta; // yyyy-MM-dd
    QString notas;
    DatosOnlineCliente online;
  };

  struct ClienteWebRow {
    int wcId = 0;
    QString firstName;
    QString lastName;
    QString email;
    QString phone;
    QString address1;
    QString postcode;
    QString city;
    QString state;
    QString country;
    QString nif;
    QString envioNombre;
    QString envioDireccion;
    QString envioCp;
    QString envioLocalidad;
    QString envioProvincia;
    QString envioPais;
    QString envioTelefono;
    QString dateCreated; // yyyy-MM-dd
  };

  enum class EstadoSyncCliente {
    EnlazadoAlDia,
    NuevoEnWeb,
    SoloEnTpvConEmail,
    CoincideSinEnlazarODiferencias,
    SinEmail
  };

  struct FilaComparacionCliente {
    EstadoSyncCliente estado = EstadoSyncCliente::SinEmail;
    bool tieneLocal = false;
    bool tieneWeb = false;
    bool seleccionado = false;
    QString detalle;
    ClienteLocalRow local;
    ClienteWebRow web;
  };

  /// @brief Configura cabeceras y comportamiento visual de las cuatro tablas.
  void configurarTablas();

  /// @brief Recarga la configuración de tienda.ini y actualiza los textos de cabecera.
  void recargarConfiguracion(bool probarEnVivo);

  /// @brief Solicita la página indicada del catálogo web en WooCommerce.
  void cargarCatalogoWeb(int pagina);

  /// @brief Carga desde MariaDB local los artículos preparados para la web.
  void cargarArticulosLocales();

  /// @brief Solicita los pedidos online desde WooCommerce según los filtros activos.
  void cargarPedidosWeb();

  /// @brief Descarga los clientes web, carga los locales y ejecuta el cruce por wc_customer_id → email → teléfono.
  void compararClientesWebYLocal();

  /// @brief Pinta la tabla de clientes aplicando los filtros de texto y estado.
  void pintarTablaClientesSync();

  /// @brief Sincroniza los checkboxes marcados desde la tabla visible hacia m_filasClientes.
  void sincronizarSeleccionDesdeTabla();

  /// @brief Construye el objeto JSON WooCommerce (/wc/v3/customers) a partir de un cliente local.
  QJsonObject construirPayloadClienteWeb(const ClienteLocalRow &loc,
                                         const WooCommerceConfig &cfg) const;

  /// @brief Procesa secuencialmente la cola de subidas TPV → Web para evitar saturar el servidor.
  void procesarSiguienteSubidaCliente(int pos);

  /// @brief Normaliza un teléfono español/internacional para emparejamiento seguro.
  static QString normalizarTelefono(const QString &tel);

  /// @brief Comprueba de forma básica si una cadena parece un correo electrónico válido.
  static bool esEmailValido(const QString &email);

  /// @brief Devuelve una etiqueta en español para un estado interno de pedido WooCommerce.
  static QString traducirEstadoPedido(const QString &estado);

  /// @brief Devuelve una etiqueta en español para el estado de un producto WooCommerce.
  static QString traducirEstadoProducto(const QString &estado);

  /// @brief Devuelve una etiqueta legible para el estado de comparación de cliente.
  static QString textoEstadoSyncCliente(EstadoSyncCliente estado);

  Ui::DialogWooCommerce *ui;
  WooCommerceClient *m_wcClient;
  int m_paginaWebActual = 1;
  int m_totalPaginasWeb = 1;

  QVector<FilaComparacionCliente> m_filasClientes;
  bool m_pintandoTablaClientes = false;

  // Estado de la cola secuencial de subida TPV → Web
  QVector<int> m_colaSubidaIndices;
  int m_subidaCreados = 0;
  int m_subidaActualizados = 0;
  int m_subidaErrores = 0;
  QStringList m_subidaMensajesError;
  bool m_subidaEnCurso = false;
};

#endif // DIALOGWOOCOMMERCE_H

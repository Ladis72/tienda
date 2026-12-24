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

  /// @brief Abre directamente la pestaña de pedidos online y refresca el listado.
  void seleccionarPestanaPedidos();

signals:
  /// @brief Emitida cuando el usuario pulsa "Pasar Pedido al TPV" sobre un pedido web.
  void pedidoOnlineSolicitadoParaTpv(const PedidoOnlineParaTpv &pedido);

private slots:
  void on_pushButtonProbarConexion_clicked();
  void on_pushButtonConfigurar_clicked();
  void on_pushButtonRefrescarWeb_clicked();
  void on_pushButtonPrevWeb_clicked();
  void on_pushButtonNextWeb_clicked();
  void on_pushButtonRefrescarLocal_clicked();
  void on_pushButtonCompararCatalogo_clicked();
  void on_pushButtonMarcarArtPendientes_clicked();
  void on_pushButtonDesmarcarArticulos_clicked();
  void on_pushButtonSyncCategorias_clicked();
  void on_pushButtonPublicarArticulos_clicked();
  void on_pushButtonRefrescarPedidos_clicked();
  void on_pushButtonVerDetallePedido_clicked();
  void on_pushButtonMarcarCompletadoWeb_clicked();
  void on_pushButtonPasarPedidoTpv_clicked();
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

  struct ArticuloLocalWebRow {
    QString cod;
    QString descripcionTpv;
    QString notas;
    double pvp = 0.0;
    int iva = 10;
    int stockOrigen = 0;
    int familiaId = 0;
    QString familiaNombre;
    int wcCategoryId = 0;
    QString fabricanteNombre;
    QString formato;
    double cantFormato = 0.0;
    QString updatedAtStr;
    QString fotoBd;
    QString rutaFotoLocal;
    QString hashFotoLocal;
    DatosOnlineArticulo online;
  };

  struct ProductoWebResumen {
    int wcId = 0;
    QString sku;
    QString name;
    QString status;
    double regularPrice = 0.0;
    bool tieneSalePrice = false;
    double salePrice = 0.0;
    bool tieneStock = false;
    int stockQty = 0;
    int wcImageId = 0;
    bool featured = false;
    double weightKg = 0.0;
    QVector<int> categoryIds;
  };

  enum class EstadoSyncArticulo {
    SoloLocal,
    NuevoParaPublicar,
    ActualizarEnWeb,
    PasarABorrador,
    EnlazadoAlDia
  };

  struct FilaComparacionArticulo {
    EstadoSyncArticulo estado = EstadoSyncArticulo::SoloLocal;
    bool tieneWeb = false;
    bool seleccionado = false;
    QString detalle;
    ArticuloLocalWebRow local;
    ProductoWebResumen web;
  };

  /// @brief Carga los artículos locales y, si se proporciona mapa web, compara precios, stock y estado.
  void cargarArticulosLocales();
  void pintarTablaArticulosSync();
  void compararCatalogoConWeb();
  void procesarSiguienteCategoriaCrear(int pos);
  void procesarSiguienteArticuloPublicar(int pos);
  static QString textoEstadoSyncArticulo(EstadoSyncArticulo estado);

  /// @brief Solicita los pedidos online desde WooCommerce según los filtros activos.
  void cargarPedidosWeb();

  /// @brief Busca o crea en `clientes` el cliente asociado a un pedido WooCommerce y devuelve su idCliente.
  int resolverOCrearClienteDesdePedido(const QJsonObject &orderObj,
                                       QString *envioTextoOut = nullptr);

  /// @brief Transforma el JSON de un pedido WooCommerce en las líneas listas para el TPV.
  PedidoOnlineParaTpv construirPedidoParaTpv(const QJsonObject &orderObj,
                                             int idCliente,
                                             const QString &envioTexto) const;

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

  QVector<FilaComparacionArticulo> m_filasArticulos;
  bool m_pintandoTablaArticulos = false;
  bool m_catalogoComparado = false;

  QVector<QJsonObject> m_pedidosWebJson;

  // Estado de la cola secuencial de subida TPV → Web (clientes)
  QVector<int> m_colaSubidaIndices;
  int m_subidaCreados = 0;
  int m_subidaActualizados = 0;
  int m_subidaErrores = 0;
  QStringList m_subidaMensajesError;
  bool m_subidaEnCurso = false;

  // Estado de la cola secuencial de categorías (TPV → Web)
  QVector<QPair<int, QString>> m_colaCategoriasCrear;
  int m_catEnlazadas = 0;
  int m_catCreadas = 0;
  int m_catErrores = 0;
  bool m_catSyncEnCurso = false;

  // Estado de la cola secuencial de artículos (TPV → Web)
  QVector<int> m_colaPublicarIndices;
  int m_artCreados = 0;
  int m_artActualizados = 0;
  int m_artBorrador = 0;
  int m_artFotosSubidas = 0;
  int m_artFotosBorradas = 0;
  int m_artErrores = 0;
  QStringList m_artMensajesError;
  bool m_artPublicacionEnCurso = false;
};

#endif // DIALOGWOOCOMMERCE_H

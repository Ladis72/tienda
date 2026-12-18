#ifndef WOOCOMMERCECLIENT_H
#define WOOCOMMERCECLIENT_H

#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QObject>
#include <QPair>
#include <QString>
#include <QUrl>
#include <QVector>
#include <functional>

/**
 * @brief Configuración de conexión a la API REST de WooCommerce.
 *
 * Se persiste en tienda.ini bajo el grupo [WooCommerce].
 */
struct WooCommerceConfig {
  bool habilitado = false;
  QString urlTienda = QStringLiteral("https://shop.emeicjac.com");
  QString consumerKey;
  QString consumerSecret;
  QString modoApi = QStringLiteral("auto"); // "auto", "wp_json", "rest_route"
  bool authEnQuery = false; // false = cabecera Authorization: Basic, true = query string HTTPS
  int timeoutSegundos = 20; // Acotado entre 5 y 120 segundos

  /// @brief Indica si hay URL y ambas claves API configuradas (no vacías).
  bool tieneCredenciales() const {
    return !urlTienda.trimmed().isEmpty() &&
           !consumerKey.trimmed().isEmpty() &&
           !consumerSecret.trimmed().isEmpty();
  }
};

/**
 * @brief Respuesta normalizada de una llamada a la API REST de WooCommerce.
 */
struct WooCommerceRespuesta {
  bool ok = false;
  int httpStatus = 0;
  QJsonDocument json;
  QString error;
  QString rutaApiUsada; // "/wp-json/wc/v3" o "/?rest_route=/wc/v3"
  int totalItems = -1;  // Cabecera X-WP-Total (-1 si no viene presente)
  int totalPaginas = -1; // Cabecera X-WP-TotalPages (-1 si no viene presente)
};

/**
 * @brief Cliente HTTP/HTTPS asíncrono para la API REST v3 de WooCommerce.
 *
 * Características:
 *  - Soporta enlaces permanentes (/wp-json/wc/v3) y enlaces simples (/?rest_route=/wc/v3),
 *    con autodetección y reintento automático en modo "auto".
 *  - Soporta autenticación por cabecera Basic Auth o por parámetros query en HTTPS.
 *  - Nunca registra claves API en logs.
 */
class WooCommerceClient : public QObject {
  Q_OBJECT

public:
  using Callback = std::function<void(const WooCommerceRespuesta &)>;

  explicit WooCommerceClient(QObject *parent = nullptr);
  explicit WooCommerceClient(const WooCommerceConfig &cfg,
                             QObject *parent = nullptr);

  /// @brief Carga la configuración desde tienda.ini ([WooCommerce]).
  static WooCommerceConfig cargarConfiguracion();

  /// @brief Guarda la configuración en tienda.ini ([WooCommerce]).
  static void guardarConfiguracion(const WooCommerceConfig &cfg);

  /// @brief Actualiza la configuración activa y reinicia la ruta autodetectada si cambia URL o modo.
  void setConfiguracion(const WooCommerceConfig &cfg);

  /// @brief Devuelve la configuración actualmente cargada en el cliente.
  const WooCommerceConfig &configuracion() const { return m_config; }

  // ── Comprobación de conectividad ──
  void probarConexion(Callback cb);

  // ── Productos ──
  void listarProductos(int pagina, int porPagina, const QString &busqueda,
                       const QString &sku, Callback cb);
  void obtenerProducto(int productId, Callback cb);
  void crearProducto(const QJsonObject &datosProducto, Callback cb);
  void actualizarProducto(int productId, const QJsonObject &datosProducto,
                          Callback cb);
  void actualizarStockProducto(int productId, int cantidad,
                               bool permitirSinStock, Callback cb);

  // ── Categorías ──
  void listarCategorias(int pagina, int porPagina, Callback cb);
  void crearCategoria(const QString &nombre, int parentId, Callback cb);

  // ── Pedidos ──
  void listarPedidos(const QString &estado, const QString &fechaDesdeIso,
                     int pagina, int porPagina, Callback cb);
  void actualizarEstadoPedido(int orderId, const QString &nuevoEstado,
                              Callback cb);

private:
  using QueryParams = QVector<QPair<QString, QString>>;

  /// @brief Normaliza la URL base de la tienda (esquema https:// si falta, sin barra final).
  static QString normalizarUrlBase(const QString &url);

  /// @brief Determina si la petición debe usar ?rest_route=/wc/v3.
  bool usarRestRouteActualmente() const;

  /// @brief Construye la URL final de petición para un endpoint de wc/v3.
  QUrl construirUrl(const QString &endpoint, const QueryParams &params,
                    bool usarRestRoute, QString *rutaUsadaOut = nullptr) const;

  /// @brief Envía la petición HTTP/HTTPS con soporte de autodetección de ruta API.
  void enviarPeticion(const QString &metodo, const QString &endpoint,
                      const QueryParams &params, const QJsonObject &cuerpo,
                      Callback cb, bool esReintentoAuto = false,
                      bool forzarRestRoute = false);

  WooCommerceConfig m_config;
  QNetworkAccessManager m_nam;
  /// Caché de ruta detectada automáticamente ("wp_json" o "rest_route") cuando modoApi == "auto"
  QString m_rutaDetectada;
};

#endif // WOOCOMMERCECLIENT_H

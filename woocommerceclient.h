#ifndef WOOCOMMERCECLIENT_H
#define WOOCOMMERCECLIENT_H

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include "base_datos.h"
#include <QHash>
#include <QObject>
#include <QPair>
#include <QString>
#include <QUrl>
#include <QVector>
#include <functional>
#include <memory>

/**
 * @brief Configuración de conexión a la API REST de WooCommerce.
 *
 * Se persiste en tienda.ini bajo el grupo [WooCommerce].
 */
struct WooCommerceConfig {
  // ── Conexión API REST ──
  bool habilitado = false;
  QString urlTienda = QStringLiteral("https://shop.emeicjac.com");
  QString consumerKey;
  QString consumerSecret;
  QString modoApi = QStringLiteral("auto"); // "auto", "wp_json", "rest_route"
  bool authEnQuery = false; // false = cabecera Authorization: Basic, true = query string HTTPS
  int timeoutSegundos = 20; // Acotado entre 5 y 120 segundos

  // ── Sincronización y Catálogo ──
  bool soloPuestoPrincipal = true;
  bool syncAutoAlGuardar = true; // Sincroniza en segundo plano al pulsar Modificar/Nuevo
  QString origenStock = QStringLiteral("tienda_local"); // "tienda_local" o "nube_total"
  bool preciosConIva = true;
  bool ocultarSiNoDisponible = true;
  int intervaloSyncMinutos = 0; // 0 = manual (desactivado), 0..1440
  QString wpUsuario;            // Opcional: usuario WP para subida de medios (/wp/v2/media)
  QString wpAppPassword;        // Opcional: contraseña de aplicación WP

  // ── Clientes y Pedidos ──
  bool syncClientesBidireccional = true;
  bool guardarMetaClientes = true;
  bool conservarDescuentoLocal = true;
  QString paisDefecto = QStringLiteral("ES"); // ISO 2 letras
  bool notificarPedidosNuevos = true;
  bool descontarStockAlImportar = true;
  bool permitirPedidosTiendaSecundaria = false; // Por defecto, solo la tienda principal (tiendas.master = 1) ve/gestiona pedidos online
  QString estadoPedidoDefecto = QStringLiteral("processing"); // "processing", "pending", "on-hold", "any"

  /// @brief Indica si hay URL y ambas claves API configuradas (no vacías).
  bool tieneCredenciales() const {
    return !urlTienda.trimmed().isEmpty() &&
           !consumerKey.trimmed().isEmpty() &&
           !consumerSecret.trimmed().isEmpty();
  }

  /// @brief Indica si hay URL, usuario WP y contraseña de aplicación para subir/borrar medios.
  bool tieneCredencialesWpMedia() const {
    return !urlTienda.trimmed().isEmpty() &&
           !wpUsuario.trimmed().isEmpty() &&
           !wpAppPassword.trimmed().isEmpty();
  }
};

/**
 * @brief Política de imagen al construir el payload de un producto para WooCommerce.
 */
enum class AccionImagenWoo {
  NoTocar,        ///< No incluye la clave "images" (conserva la foto actual en la web)
  AsignarMediaId, ///< Envía "images": [{"id": wcMediaId}]
  BorrarImagen    ///< Envía "images": [] para quitar la foto del producto en la web
};

/**
 * @brief Alcance del payload al enviar un producto a WooCommerce.
 */
enum class ModoActualizacionWoo {
  Completo,  ///< Creación de producto nuevo o regeneración explícita (envía todos los campos)
  Rutinario  ///< Actualización rutinaria: solo precio, stock, estado/visibilidad, GTIN y precio/unidad
};

/**
 * @brief Resultado de validación de resolución de una imagen local para Google Merchant Center.
 */
struct InfoResolucionImagen {
  bool valida = false;
  int ancho = 0;
  int alto = 0;
  bool cumpleMinimoGmc = false;      ///< true si ancho >= 500 y alto >= 500 px
  bool cumpleRecomendadoGmc = false; ///< true si ancho >= 800 y alto >= 800 px
  QString aviso;                     ///< Mensaje legible si no alcanza el mínimo o recomendado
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
  /// @brief Recorre paginadamente todos los productos de WooCommerce (máx. 50 páginas / 5.000 productos).
  void listarTodosLosProductos(
      std::function<void(bool ok, const QJsonArray &productos,
                         const QString &error)> cb);
  void obtenerProducto(int productId, Callback cb);
  void crearProducto(const QJsonObject &datosProducto, Callback cb);
  void actualizarProducto(int productId, const QJsonObject &datosProducto,
                          Callback cb);
  void actualizarStockProducto(int productId, int cantidad,
                               bool permitirSinStock, Callback cb);

  // ── Categorías ──
  void listarCategorias(int pagina, int porPagina, Callback cb);
  /// @brief Recorre paginadamente todas las categorías de WooCommerce (máx. 20 páginas).
  void listarTodasLasCategorias(
      std::function<void(bool ok, const QJsonArray &categorias,
                         const QString &error)> cb);
  void crearCategoria(const QString &nombre, int parentId, Callback cb);

  // ── Marcas nativas (/wc/v3/products/brands) ──
  void listarMarcas(int pagina, int porPagina, Callback cb);
  /// @brief Recorre paginadamente todas las marcas de WooCommerce (máx. 20 páginas).
  void listarTodasLasMarcas(
      std::function<void(bool ok, const QJsonArray &marcas,
                         const QString &error)> cb);
  void crearMarca(const QString &nombre, Callback cb);
  /// @brief Busca o crea la marca nativa en WooCommerce usando caché local por sesión.
  /// Devuelve 0 (sin bloquear la publicación) si está vacía, es "Sin fabricante" o falla la API.
  void resolverMarcaWoo(const QString &nombreMarca,
                        std::function<void(int wcBrandId)> cb);

  // ── Etiquetas de producto (/wc/v3/products/tags) ──
  void listarTags(int pagina, int porPagina, Callback cb);
  /// @brief Recorre paginadamente todas las etiquetas de WooCommerce (máx. 20 páginas).
  void listarTodasLasTags(
      std::function<void(bool ok, const QJsonArray &tags,
                         const QString &error)> cb);
  void crearTag(const QString &nombre, const QString &slug, Callback cb);
  void actualizarTag(int tagId, const QString &nombre, const QString &slug,
                     Callback cb);
  void eliminarTag(int tagId, Callback cb);

  /// @brief Mapea el % de IVA del TPV al slug de clase fiscal real de WooCommerce.
  static QString mapearClaseIvaWoo(int iva);

  /// @brief Comprueba si el código cumple formato GTIN (8, 12, 13 o 14 dígitos).
  static bool esGtinValido(const QString &cod);

  /// @brief Expande abreviaturas habituales del TPV para generar un título web limpio.
  static QString limpiarTituloWeb(const QString &titulo);

  /// @brief Limpia el HTML generado por Qt (qrichtext), dejando solo etiquetas semánticas básicas.
  static QString limpiarHtmlDescripcion(const QString &html);

  /// @brief Calcula la medida estándar de precio por unidad para Google Merchant Center
  /// (ej. "60 ct", "300 g", "250 ml") a partir de formato/cantFormato o del título del producto.
  static QString calcularUnitPricingMeasure(const QString &formato,
                                            double cantFormato,
                                            const QString &descripcionTpv = QString());

  /// @brief Detecta términos terapéuticos prohibidos por normativa UE (1924/2006, 1169/2011, 1223/2009)
  /// fuera de la sección de precauciones/contraindicaciones.
  static QStringList detectarTerminosProhibidosUe(const QString &htmlOtexto);

  /// @brief Comprueba si la resolución de una imagen local cumple los requisitos de Google Merchant Center
  /// (mínimo 500x500 px, recomendado >= 800x800 px).
  static InfoResolucionImagen verificarResolucionImagen(const QString &rutaArchivo);

  /// @brief Construye el JSON de producto compatible con shop.emeicjac.com / nutraactiva.com y Google Merchant Center.
  /// En modo Rutinario solo envía precio, stock, estado/visibilidad, GTIN y unit_pricing_measure
  /// (no incluye name, sku, type, description, weight, categories, brands ni images).
  /// La clave 'brands' solo se incluye cuando modo == Completo y wcBrandId > 0.
  /// La clave 'images' solo se incluye cuando modo == Completo y accionImagen != AccionImagenWoo::NoTocar.
  static QJsonObject construirPayloadProducto(
      const QString &cod, const QString &descripcionTpv, const QString &notas,
      double pvp, int iva, int stockWeb, int familiaId, int wcCategoryId,
      const QString &fabricanteNombre, const DatosOnlineArticulo &online,
      bool publicar, const QString &updatedAtStr = QString(),
      AccionImagenWoo accionImagen = AccionImagenWoo::NoTocar,
      int wcMediaId = 0, bool preciosConIva = true,
      const QString &formato = QString(), double cantFormato = 0.0,
      int wcBrandId = 0,
      ModoActualizacionWoo modo = ModoActualizacionWoo::Completo,
      const QList<int> &wcTagIds = QList<int>());

  /// @brief Construye el JSON de cliente compatible con WooCommerce (/wc/v3/customers).
  static QJsonObject construirPayloadCliente(
      int idCliente, const QString &nombre, const QString &apellidos,
      const QString &direccion, const QString &cp, const QString &localidad,
      const QString &provincia, const QString &nif, const QString &telefono,
      const QString &mail, double descuento, const DatosOnlineCliente &online,
      const WooCommerceConfig &cfg);

  // ── Pedidos ──
  void listarPedidos(const QString &estado, const QString &fechaDesdeIso,
                     int pagina, int porPagina, Callback cb);
  void actualizarEstadoPedido(int orderId, const QString &nuevoEstado,
                              Callback cb);

  // ── Clientes ──
  void listarClientes(int pagina, int porPagina, const QString &busqueda,
                      const QString &email, Callback cb);
  /// @brief Recorre paginadamente todos los clientes de WooCommerce (máx. 50 páginas / 5.000 clientes).
  void listarTodosLosClientes(
      std::function<void(bool ok, const QJsonArray &clientes,
                         const QString &error)> cb);
  void crearCliente(const QJsonObject &datosCliente, Callback cb);
  void actualizarCliente(int customerId, const QJsonObject &datosCliente,
                         Callback cb);

  // ── Medios WordPress (/wp/v2) ──
  /// @brief Comprueba las credenciales de WordPress (Application Password) llamando a /wp/v2/users/me.
  void probarConexionWpMedia(Callback cb);
  /// @brief Sube un archivo de imagen local a la biblioteca de medios de WordPress (/wp/v2/media).
  void subirImagenWp(const QString &rutaArchivo, const QString &nombreDestino,
                     Callback cb);
  /// @brief Elimina permanentemente un medio de WordPress (/wp/v2/media/<id>?force=true).
  void eliminarImagenWp(int mediaId, Callback cb);

private:
  using QueryParams = QVector<QPair<QString, QString>>;

  /// @brief Normaliza la URL base de la tienda (esquema https:// si falta, sin barra final).
  static QString normalizarUrlBase(const QString &url);

  /// @brief Determina si la petición debe usar ?rest_route=/wc/v3.
  bool usarRestRouteActualmente() const;

  /// @brief Construye la URL final de petición para un endpoint de wc/v3.
  QUrl construirUrl(const QString &endpoint, const QueryParams &params,
                    bool usarRestRoute, QString *rutaUsadaOut = nullptr) const;

  /// @brief Construye la URL final de petición para un endpoint de wp/v2.
  QUrl construirUrlWpV2(const QString &endpoint, const QueryParams &params,
                        bool usarRestRoute, QString *rutaUsadaOut = nullptr) const;

  /// @brief Envía la petición HTTP/HTTPS con soporte de autodetección de ruta API.
  void enviarPeticion(const QString &metodo, const QString &endpoint,
                      const QueryParams &params, const QJsonObject &cuerpo,
                      Callback cb, bool esReintentoAuto = false,
                      bool forzarRestRoute = false);

  /// @brief Envía una petición HTTP/HTTPS a WordPress REST API v2 usando Application Password.
  void enviarPeticionWpV2(const QString &metodo, const QString &endpoint,
                          const QueryParams &params,
                          const QByteArray &cuerpoBinario,
                          const QString &contentType,
                          const QString &contentDisposition, Callback cb,
                          bool esReintentoAuto = false,
                          bool forzarRestRoute = false);

  /// @brief Helper recursivo para descargar todas las páginas de clientes.
  void descargarPaginaClientes(
      int pagina, std::shared_ptr<QJsonArray> acumulado,
      std::function<void(bool ok, const QJsonArray &clientes,
                         const QString &error)> cb);

  /// @brief Helper recursivo para descargar todas las páginas de productos.
  void descargarPaginaProductos(
      int pagina, std::shared_ptr<QJsonArray> acumulado,
      std::function<void(bool ok, const QJsonArray &productos,
                         const QString &error)> cb);

  /// @brief Helper recursivo para descargar todas las páginas de categorías.
  void descargarPaginaCategorias(
      int pagina, std::shared_ptr<QJsonArray> acumulado,
      std::function<void(bool ok, const QJsonArray &categorias,
                         const QString &error)> cb);

  /// @brief Helper recursivo para descargar todas las páginas de marcas.
  void descargarPaginaMarcas(
      int pagina, std::shared_ptr<QJsonArray> acumulado,
      std::function<void(bool ok, const QJsonArray &marcas,
                         const QString &error)> cb);

  /// @brief Helper recursivo para descargar todas las páginas de etiquetas.
  void descargarPaginaTags(
      int pagina, std::shared_ptr<QJsonArray> acumulado,
      std::function<void(bool ok, const QJsonArray &tags,
                         const QString &error)> cb);

  WooCommerceConfig m_config;
  QNetworkAccessManager m_nam;
  /// Caché de ruta detectada automáticamente ("wp_json" o "rest_route") cuando modoApi == "auto"
  QString m_rutaDetectada;
  /// Caché de sesión de marcas nativas WooCommerce (nombre en minúsculas -> term_id)
  QHash<QString, int> m_cacheMarcas;
  bool m_marcasCargadas = false;
  bool m_marcasApiNoDisponible = false;
};

#endif // WOOCOMMERCECLIENT_H

#include "woocommerceclient.h"
#include "configuracion.h"

#include <QBuffer>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QImageReader>
#include <QImageWriter>
#include <QJsonParseError>
#include <QMimeDatabase>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPainter>
#include <QPointer>
#include <QRegularExpression>
#include <QSet>
#include <QSettings>
#include <QTextDocument>
#include <QUrlQuery>

namespace {

/// @brief Convierte un entero de cabecera HTTP a int, devolviendo -1 si no existe o no es válido.
int leerCabeceraEntero(QNetworkReply *reply, const QByteArray &nombre) {
  if (!reply || !reply->hasRawHeader(nombre))
    return -1;
  bool ok = false;
  const int valor = QString::fromLatin1(reply->rawHeader(nombre)).trimmed().toInt(&ok);
  return ok ? valor : -1;
}

/// @brief Construye un mensaje de error legible en español a partir del fallo HTTP/JSON de WooCommerce.
QString construirMensajeError(QNetworkReply *reply, int httpStatus,
                              const QByteArray &rawBody,
                              const QJsonDocument &doc) {
  // Priorizar el mensaje oficial devuelto por WordPress / WooCommerce si viene en JSON
  if (doc.isObject()) {
    const QJsonObject obj = doc.object();
    const QString msg = obj.value("message").toString().trimmed();
    const QString code = obj.value("code").toString().trimmed();
    if (!msg.isEmpty()) {
      QString detalle = code.isEmpty()
                            ? msg
                            : QStringLiteral("%1 (%2)").arg(msg, code);
      if (httpStatus == 401 || httpStatus == 403) {
        detalle += QStringLiteral(
            ". Comprueba las claves API (Lectura/Escritura) o activa el envío "
            "en parámetros URL si el servidor filtra la cabecera Authorization.");
      }
      return detalle;
    }
  }

  if (httpStatus == 401) {
    return QStringLiteral(
        "No autorizado (HTTP 401). Revisa la Consumer Key / Consumer Secret o "
        "activa 'Enviar claves en parámetros URL' si el servidor filtra la cabecera Authorization.");
  }
  if (httpStatus == 403) {
    return QStringLiteral(
        "Acceso denegado (HTTP 403). Comprueba que la clave API tiene permisos "
        "de Lectura/Escritura y que ningún cortafuegos bloquea la petición.");
  }
  if (httpStatus == 404) {
    return QStringLiteral(
        "Endpoint no encontrado (HTTP 404). Comprueba la URL de la tienda o "
        "el modo de API (enlaces permanentes vs ?rest_route=).");
  }
  if (httpStatus == 429) {
    return QStringLiteral(
        "Demasiadas peticiones (HTTP 429). El servidor de WooCommerce ha limitado "
        "temporalmente la tasa de peticiones; espera unos segundos y reintenta.");
  }
  if (httpStatus >= 500 && httpStatus < 600) {
    return QStringLiteral(
        "Error interno o saturación en el servidor WooCommerce (HTTP %1). "
        "Inténtalo de nuevo en unos instantes.")
        .arg(httpStatus);
  }

  if (reply && reply->error() != QNetworkReply::NoError) {
    return reply->errorString();
  }

  const QString texto = QString::fromUtf8(rawBody).trimmed().left(240);
  if (!texto.isEmpty()) {
    return QStringLiteral("Respuesta inesperada (HTTP %1): %2")
        .arg(httpStatus)
        .arg(texto);
  }
  return QStringLiteral("Error desconocido al comunicar con WooCommerce (HTTP %1).")
      .arg(httpStatus);
}

} // namespace

WooCommerceClient::WooCommerceClient(QObject *parent)
    : QObject(parent), m_config(cargarConfiguracion()) {}

WooCommerceClient::WooCommerceClient(const WooCommerceConfig &cfg,
                                     QObject *parent)
    : QObject(parent), m_config(cfg) {}

/**
 * @brief Carga la configuración de WooCommerce desde tienda.ini ([WooCommerce]).
 *
 * Respeta el mecanismo global de override por usuario mediante Configuracion::rutaIniLectura().
 */
WooCommerceConfig WooCommerceClient::cargarConfiguracion() {
  WooCommerceConfig cfg;
  const QString iniPath = Configuracion::rutaIniLectura("WooCommerce/url");
  QSettings settings(iniPath, QSettings::IniFormat);
  settings.beginGroup("WooCommerce");
  // Conexión API
  cfg.habilitado = settings.value("habilitado", false).toBool();
  const QString url = settings.value("url", cfg.urlTienda).toString().trimmed();
  if (!url.isEmpty())
    cfg.urlTienda = url;
  cfg.consumerKey = settings.value("consumerKey", QString()).toString().trimmed();
  cfg.consumerSecret = settings.value("consumerSecret", QString()).toString().trimmed();
  const QString modo = settings.value("modoApi", QStringLiteral("auto")).toString().trimmed();
  if (modo == QLatin1String("wp_json") || modo == QLatin1String("rest_route") ||
      modo == QLatin1String("auto")) {
    cfg.modoApi = modo;
  } else {
    cfg.modoApi = QStringLiteral("auto");
  }
  cfg.authEnQuery = settings.value("authEnQuery", false).toBool();
  cfg.timeoutSegundos = qBound(5, settings.value("timeoutSegundos", 20).toInt(), 120);

  // Sincronización y Catálogo
  cfg.soloPuestoPrincipal = settings.value("soloPuestoPrincipal", true).toBool();
  cfg.syncAutoAlGuardar = settings.value("syncAutoAlGuardar", true).toBool();
  const QString origenStock =
      settings.value("origenStock", QStringLiteral("tienda_local")).toString().trimmed();
  cfg.origenStock = (origenStock == QLatin1String("nube_total"))
                        ? QStringLiteral("nube_total")
                        : QStringLiteral("tienda_local");
  cfg.preciosConIva = settings.value("preciosConIva", true).toBool();
  cfg.ocultarSiNoDisponible = settings.value("ocultarSiNoDisponible", true).toBool();
  cfg.intervaloSyncMinutos = qBound(0, settings.value("intervaloSyncMinutos", 0).toInt(), 1440);
  cfg.wpUsuario = settings.value("wpUsuario", QString()).toString().trimmed();
  cfg.wpAppPassword = settings.value("wpAppPassword", QString()).toString().trimmed();

  // Clientes y Pedidos
  cfg.syncClientesBidireccional = settings.value("syncClientesBidireccional", true).toBool();
  cfg.guardarMetaClientes = settings.value("guardarMetaClientes", true).toBool();
  cfg.conservarDescuentoLocal = settings.value("conservarDescuentoLocal", true).toBool();
  const QString pais = settings.value("paisDefecto", QStringLiteral("ES")).toString().trimmed().toUpper().left(2);
  cfg.paisDefecto = pais.isEmpty() ? QStringLiteral("ES") : pais;
  cfg.notificarPedidosNuevos = settings.value("notificarPedidosNuevos", true).toBool();
  cfg.descontarStockAlImportar = settings.value("descontarStockAlImportar", true).toBool();
  cfg.permitirPedidosTiendaSecundaria = settings.value("permitirPedidosTiendaSecundaria", false).toBool();
  const QString estadoPed =
      settings.value("estadoPedidoDefecto", QStringLiteral("processing")).toString().trimmed();
  if (estadoPed == QLatin1String("processing") ||
      estadoPed == QLatin1String("pending") ||
      estadoPed == QLatin1String("on-hold") ||
      estadoPed == QLatin1String("any")) {
    cfg.estadoPedidoDefecto = estadoPed;
  } else {
    cfg.estadoPedidoDefecto = QStringLiteral("processing");
  }
  settings.endGroup();
  return cfg;
}

/**
 * @brief Guarda la configuración de WooCommerce en tienda.ini ([WooCommerce]).
 *
 * Utiliza Configuracion::rutaIniEscritura() para hacer fallback automático al ini de usuario
 * si /opt/tienda/tienda.ini no fuese escribible.
 */
void WooCommerceClient::guardarConfiguracion(const WooCommerceConfig &cfg) {
  const QString iniPath = Configuracion::rutaIniEscritura();
  QSettings settings(iniPath, QSettings::IniFormat);
  settings.beginGroup("WooCommerce");
  // Conexión API
  settings.setValue("habilitado", cfg.habilitado);
  settings.setValue("url", normalizarUrlBase(cfg.urlTienda));
  settings.setValue("consumerKey", cfg.consumerKey.trimmed());
  settings.setValue("consumerSecret", cfg.consumerSecret.trimmed());
  const QString modo =
      (cfg.modoApi == QLatin1String("wp_json") ||
       cfg.modoApi == QLatin1String("rest_route"))
          ? cfg.modoApi
          : QStringLiteral("auto");
  settings.setValue("modoApi", modo);
  settings.setValue("authEnQuery", cfg.authEnQuery);
  settings.setValue("timeoutSegundos", qBound(5, cfg.timeoutSegundos, 120));

  // Sincronización y Catálogo
  settings.setValue("soloPuestoPrincipal", cfg.soloPuestoPrincipal);
  settings.setValue("syncAutoAlGuardar", cfg.syncAutoAlGuardar);
  settings.setValue("origenStock",
                    (cfg.origenStock == QLatin1String("nube_total"))
                        ? QStringLiteral("nube_total")
                        : QStringLiteral("tienda_local"));
  settings.setValue("preciosConIva", cfg.preciosConIva);
  settings.setValue("ocultarSiNoDisponible", cfg.ocultarSiNoDisponible);
  settings.setValue("intervaloSyncMinutos", qBound(0, cfg.intervaloSyncMinutos, 1440));
  settings.setValue("wpUsuario", cfg.wpUsuario.trimmed());
  settings.setValue("wpAppPassword", cfg.wpAppPassword.trimmed());

  // Clientes y Pedidos
  settings.setValue("syncClientesBidireccional", cfg.syncClientesBidireccional);
  settings.setValue("guardarMetaClientes", cfg.guardarMetaClientes);
  settings.setValue("conservarDescuentoLocal", cfg.conservarDescuentoLocal);
  const QString pais = cfg.paisDefecto.trimmed().toUpper().left(2);
  settings.setValue("paisDefecto", pais.isEmpty() ? QStringLiteral("ES") : pais);
  settings.setValue("notificarPedidosNuevos", cfg.notificarPedidosNuevos);
  settings.setValue("descontarStockAlImportar", cfg.descontarStockAlImportar);
  settings.setValue("permitirPedidosTiendaSecundaria", cfg.permitirPedidosTiendaSecundaria);
  const QString estadoPed =
      (cfg.estadoPedidoDefecto == QLatin1String("pending") ||
       cfg.estadoPedidoDefecto == QLatin1String("on-hold") ||
       cfg.estadoPedidoDefecto == QLatin1String("any"))
          ? cfg.estadoPedidoDefecto
          : QStringLiteral("processing");
  settings.setValue("estadoPedidoDefecto", estadoPed);
  settings.endGroup();
  settings.sync();
  if (QFile::exists(iniPath)) {
    QFile::setPermissions(iniPath,
                          QFileDevice::ReadOwner | QFileDevice::WriteOwner);
  }
}

void WooCommerceClient::setConfiguracion(const WooCommerceConfig &cfg) {
  const QString urlAnterior = normalizarUrlBase(m_config.urlTienda);
  const QString urlNueva = normalizarUrlBase(cfg.urlTienda);
  if (urlAnterior != urlNueva || m_config.modoApi != cfg.modoApi) {
    // Reiniciar la autodetección de ruta y la caché de marcas si cambia el servidor o el modo elegido
    m_rutaDetectada.clear();
    m_cacheMarcas.clear();
    m_marcasCargadas = false;
    m_marcasApiNoDisponible = false;
  }
  m_config = cfg;
}

/**
 * @brief Normaliza la URL base eliminando barras finales y añadiendo https:// si no tiene esquema.
 */
QString WooCommerceClient::normalizarUrlBase(const QString &url) {
  QString limpia = url.trimmed();
  if (limpia.isEmpty())
    return QString();
  if (!limpia.startsWith(QLatin1String("http://"), Qt::CaseInsensitive) &&
      !limpia.startsWith(QLatin1String("https://"), Qt::CaseInsensitive)) {
    limpia.prepend(QLatin1String("https://"));
  }
  while (limpia.endsWith(QLatin1Char('/'))) {
    limpia.chop(1);
  }
  return limpia;
}

static bool esUrlHttpsValida(const QUrl &url) {
  return url.isValid() &&
         url.scheme().compare(QLatin1String("https"), Qt::CaseInsensitive) == 0 &&
         !url.host().trimmed().isEmpty();
}

bool WooCommerceClient::usarRestRouteActualmente() const {
  if (m_config.modoApi == QLatin1String("rest_route"))
    return true;
  if (m_config.modoApi == QLatin1String("wp_json"))
    return false;
  // En modo "auto" se reutiliza la ruta si ya se detectó previamente
  return (m_rutaDetectada == QLatin1String("rest_route"));
}

/**
 * @brief Construye la URL final para WooCommerce v3 según el modo de enlaces permanentes.
 */
QUrl WooCommerceClient::construirUrl(const QString &endpoint,
                                     const QueryParams &params,
                                     bool usarRestRoute,
                                     QString *rutaUsadaOut) const {
  const QString base = normalizarUrlBase(m_config.urlTienda);
  QString ep = endpoint.trimmed();
  while (ep.startsWith(QLatin1Char('/')))
    ep.remove(0, 1);

  QUrl url;
  QUrlQuery query;

  if (usarRestRoute) {
    url = QUrl(base + QStringLiteral("/"));
    const QString rutaWc = ep.isEmpty()
                               ? QStringLiteral("/wc/v3")
                               : QStringLiteral("/wc/v3/") + ep;
    query.addQueryItem(QStringLiteral("rest_route"), rutaWc);
    if (rutaUsadaOut)
      *rutaUsadaOut = QStringLiteral("/?rest_route=/wc/v3");
  } else {
    const QString path = ep.isEmpty()
                             ? QStringLiteral("/wp-json/wc/v3")
                             : QStringLiteral("/wp-json/wc/v3/") + ep;
    url = QUrl(base + path);
    if (rutaUsadaOut)
      *rutaUsadaOut = QStringLiteral("/wp-json/wc/v3");
  }

  for (const auto &par : params) {
    if (!par.first.isEmpty())
      query.addQueryItem(par.first, par.second);
  }

  // Modo alternativo para servidores que filtran la cabecera HTTP Authorization
  if (m_config.authEnQuery) {
    query.addQueryItem(QStringLiteral("consumer_key"),
                       m_config.consumerKey.trimmed());
    query.addQueryItem(QStringLiteral("consumer_secret"),
                       m_config.consumerSecret.trimmed());
  }

  url.setQuery(query);
  return url;
}

/**
 * @brief Despachador principal HTTP/HTTPS asíncrono con autodetección de /wp-json/wc/v3 vs ?rest_route=.
 */
void WooCommerceClient::enviarPeticion(const QString &metodo,
                                       const QString &endpoint,
                                       const QueryParams &params,
                                       const QJsonObject &cuerpo,
                                       Callback cb, bool esReintentoAuto,
                                       bool forzarRestRoute) {
  if (!m_config.tieneCredenciales()) {
    if (cb) {
      WooCommerceRespuesta resp;
      resp.error = tr(
          "Faltan datos de conexión de WooCommerce (URL, Consumer Key o Consumer Secret).");
      cb(resp);
    }
    return;
  }

  const bool usarRestRoute =
      esReintentoAuto ? forzarRestRoute : usarRestRouteActualmente();

  QString rutaUsada;
  const QUrl url = construirUrl(endpoint, params, usarRestRoute, &rutaUsada);
  if (!esUrlHttpsValida(url)) {
    if (cb) {
      WooCommerceRespuesta resp;
      resp.error = tr("La URL de la tienda online debe usar HTTPS y un dominio válido: %1")
                       .arg(m_config.urlTienda);
      cb(resp);
    }
    return;
  }

  QNetworkRequest req(url);
  req.setTransferTimeout(qBound(5, m_config.timeoutSegundos, 120) * 1000);
  req.setRawHeader("Accept", "application/json");
  req.setRawHeader("User-Agent", "TiendaTPV-WooCommerce/3.0");

  // Autenticación estándar Basic Auth (si no está activado el envío por query string)
  if (!m_config.authEnQuery) {
    const QByteArray credenciales =
        (m_config.consumerKey.trimmed() + QLatin1Char(':') +
         m_config.consumerSecret.trimmed())
            .toUtf8();
    req.setRawHeader("Authorization",
                     QByteArrayLiteral("Basic ") + credenciales.toBase64());
  }

  QByteArray payload;
  const QString metodoUpper = metodo.toUpper();
  QNetworkReply *reply = nullptr;
  if (metodoUpper == QLatin1String("GET")) {
    reply = m_nam.get(req);
  } else if (metodoUpper == QLatin1String("POST")) {
    req.setHeader(QNetworkRequest::ContentTypeHeader,
                  QStringLiteral("application/json; charset=utf-8"));
    payload = QJsonDocument(cuerpo).toJson(QJsonDocument::Compact);
    reply = m_nam.post(req, payload);
  } else if (metodoUpper == QLatin1String("PUT")) {
    req.setHeader(QNetworkRequest::ContentTypeHeader,
                  QStringLiteral("application/json; charset=utf-8"));
    payload = QJsonDocument(cuerpo).toJson(QJsonDocument::Compact);
    reply = m_nam.put(req, payload);
  } else if (metodoUpper == QLatin1String("DELETE")) {
    reply = m_nam.deleteResource(req);
  } else {
    if (cb) {
      WooCommerceRespuesta resp;
      resp.error = tr("Método HTTP no soportado: %1").arg(metodo);
      cb(resp);
    }
    return;
  }

  QPointer<WooCommerceClient> self(this);
  connect(reply, &QNetworkReply::finished, this,
          [self, reply, metodoUpper, endpoint, params, cuerpo, cb,
           esReintentoAuto, usarRestRoute, rutaUsada]() {
            reply->deleteLater();
            if (!self)
              return;

            const int httpStatus =
                reply->attribute(QNetworkRequest::HttpStatusCodeAttribute)
                    .toInt();
            const QByteArray rawBody = reply->readAll();
            QJsonParseError parseError;
            const QJsonDocument doc =
                QJsonDocument::fromJson(rawBody, &parseError);

            // Autodetección: si en modo "auto" /wp-json/wc/v3 devuelve un 404 HTML
            // (no JSON de WooCommerce con clave "code"), cambiar a ?rest_route=/wc/v3 y reintentar una vez
            const bool es404DeRutaWp =
                (httpStatus == 404) &&
                (!doc.isObject() || !doc.object().contains(QLatin1String("code")));
            if (!esReintentoAuto &&
                self->m_config.modoApi == QLatin1String("auto") &&
                !usarRestRoute && es404DeRutaWp) {
              self->m_rutaDetectada = QStringLiteral("rest_route");
              self->enviarPeticion(metodoUpper, endpoint, params, cuerpo, cb,
                                   true, true);
              return;
            }

            WooCommerceRespuesta resp;
            resp.httpStatus = httpStatus;
            resp.rutaApiUsada = rutaUsada;
            resp.totalItems = leerCabeceraEntero(reply, "X-WP-Total");
            resp.totalPaginas = leerCabeceraEntero(reply, "X-WP-TotalPages");
            resp.json = doc;

            if (reply->error() == QNetworkReply::NoError &&
                httpStatus >= 200 && httpStatus < 300) {
              if (self->m_config.modoApi == QLatin1String("auto")) {
                self->m_rutaDetectada = usarRestRoute
                                            ? QStringLiteral("rest_route")
                                            : QStringLiteral("wp_json");
              }
              if (parseError.error == QJsonParseError::NoError) {
                resp.ok = true;
              } else {
                resp.ok = false;
                resp.error = tr("Respuesta JSON no válida desde WooCommerce: %1")
                                 .arg(parseError.errorString());
              }
            } else {
              resp.ok = false;
              resp.error =
                  construirMensajeError(reply, httpStatus, rawBody, doc);
            }

            if (cb)
              cb(resp);
          });
}

// ── Comprobación de conectividad ──

void WooCommerceClient::probarConexion(Callback cb) {
  QueryParams params;
  params.append({QStringLiteral("per_page"), QStringLiteral("1")});
  enviarPeticion(QStringLiteral("GET"), QStringLiteral("products"), params,
                 QJsonObject(), std::move(cb));
}

// ── Productos ──

void WooCommerceClient::listarProductos(int pagina, int porPagina,
                                        const QString &busqueda,
                                        const QString &sku, Callback cb) {
  QueryParams params;
  params.append({QStringLiteral("page"), QString::number(qMax(1, pagina))});
  params.append(
      {QStringLiteral("per_page"), QString::number(qBound(1, porPagina, 100))});
  if (!busqueda.trimmed().isEmpty())
    params.append({QStringLiteral("search"), busqueda.trimmed()});
  if (!sku.trimmed().isEmpty())
    params.append({QStringLiteral("sku"), sku.trimmed()});
  enviarPeticion(QStringLiteral("GET"), QStringLiteral("products"), params,
                 QJsonObject(), std::move(cb));
}

void WooCommerceClient::listarTodosLosProductos(
    std::function<void(bool ok, const QJsonArray &productos,
                       const QString &error)> cb) {
  auto acumulado = std::make_shared<QJsonArray>();
  descargarPaginaProductos(1, acumulado, std::move(cb));
}

void WooCommerceClient::descargarPaginaProductos(
    int pagina, std::shared_ptr<QJsonArray> acumulado,
    std::function<void(bool ok, const QJsonArray &productos,
                       const QString &error)> cb) {
  constexpr int kMaxPaginasProductos = 50; // Límite de seguridad: 5.000 productos
  constexpr int kPorPagina = 100;

  QPointer<WooCommerceClient> self(this);
  listarProductos(
      pagina, kPorPagina, QString(), QString(),
      [self, pagina, acumulado, cb](const WooCommerceRespuesta &resp) {
        if (!self)
          return;
        if (!resp.ok) {
          if (cb)
            cb(false, QJsonArray(), resp.error);
          return;
        }
        const QJsonArray lote = resp.json.array();
        for (const QJsonValue &v : lote) {
          acumulado->append(v);
        }

        const bool hayMasPorHeader =
            (resp.totalPaginas > 0 && pagina < resp.totalPaginas);
        const bool hayMasPorTamano =
            (resp.totalPaginas <= 0 && lote.size() == kPorPagina);
        if (hayMasPorHeader || hayMasPorTamano) {
          if (pagina < kMaxPaginasProductos) {
            self->descargarPaginaProductos(pagina + 1, acumulado, cb);
            return;
          }
          if (cb) {
            cb(false, QJsonArray(),
               tr("Descarga de productos truncada: se alcanzó el límite de %1 páginas.")
                   .arg(kMaxPaginasProductos));
          }
          return;
        }

        if (cb)
          cb(true, *acumulado, QString());
      });
}

void WooCommerceClient::obtenerProducto(int productId, Callback cb) {
  enviarPeticion(QStringLiteral("GET"),
                 QStringLiteral("products/%1").arg(productId), QueryParams(),
                 QJsonObject(), std::move(cb));
}

void WooCommerceClient::crearProducto(const QJsonObject &datosProducto,
                                      Callback cb) {
  enviarPeticion(QStringLiteral("POST"), QStringLiteral("products"),
                 QueryParams(), datosProducto, std::move(cb));
}

void WooCommerceClient::actualizarProducto(int productId,
                                           const QJsonObject &datosProducto,
                                           Callback cb) {
  enviarPeticion(QStringLiteral("PUT"),
                 QStringLiteral("products/%1").arg(productId), QueryParams(),
                 datosProducto, std::move(cb));
}

void WooCommerceClient::actualizarStockProducto(int productId, int cantidad,
                                                bool permitirSinStock,
                                                Callback cb) {
  const int stockSeguro = qMax(0, cantidad);
  QJsonObject body;
  body[QStringLiteral("manage_stock")] = true;
  body[QStringLiteral("stock_quantity")] = stockSeguro;
  body[QStringLiteral("backorders")] =
      permitirSinStock ? QStringLiteral("yes") : QStringLiteral("no");
  body[QStringLiteral("stock_status")] =
      (stockSeguro > 0)
          ? QStringLiteral("instock")
          : (permitirSinStock ? QStringLiteral("onbackorder")
                              : QStringLiteral("outofstock"));
  actualizarProducto(productId, body, std::move(cb));
}

// ── Categorías ──

void WooCommerceClient::listarCategorias(int pagina, int porPagina,
                                         Callback cb) {
  QueryParams params;
  params.append({QStringLiteral("page"), QString::number(qMax(1, pagina))});
  params.append(
      {QStringLiteral("per_page"), QString::number(qBound(1, porPagina, 100))});
  enviarPeticion(QStringLiteral("GET"), QStringLiteral("products/categories"),
                 params, QJsonObject(), std::move(cb));
}

void WooCommerceClient::listarTodasLasCategorias(
    std::function<void(bool ok, const QJsonArray &categorias,
                       const QString &error)> cb) {
  auto acumulado = std::make_shared<QJsonArray>();
  descargarPaginaCategorias(1, acumulado, std::move(cb));
}

void WooCommerceClient::descargarPaginaCategorias(
    int pagina, std::shared_ptr<QJsonArray> acumulado,
    std::function<void(bool ok, const QJsonArray &categorias,
                       const QString &error)> cb) {
  constexpr int kMaxPaginasCategorias = 20;
  constexpr int kPorPagina = 100;

  QPointer<WooCommerceClient> self(this);
  listarCategorias(
      pagina, kPorPagina,
      [self, pagina, acumulado, cb](const WooCommerceRespuesta &resp) {
        if (!self)
          return;
        if (!resp.ok) {
          if (cb)
            cb(false, QJsonArray(), resp.error);
          return;
        }
        const QJsonArray lote = resp.json.array();
        for (const QJsonValue &v : lote) {
          acumulado->append(v);
        }

        const bool hayMasPorHeader =
            (resp.totalPaginas > 0 && pagina < resp.totalPaginas);
        const bool hayMasPorTamano =
            (resp.totalPaginas <= 0 && lote.size() == kPorPagina);
        if (hayMasPorHeader || hayMasPorTamano) {
          if (pagina < kMaxPaginasCategorias) {
            self->descargarPaginaCategorias(pagina + 1, acumulado, cb);
            return;
          }
          if (cb) {
            cb(false, QJsonArray(),
               tr("Descarga de categorías truncada: se alcanzó el límite de %1 páginas.")
                   .arg(kMaxPaginasCategorias));
          }
          return;
        }

        if (cb)
          cb(true, *acumulado, QString());
      });
}

void WooCommerceClient::crearCategoria(const QString &nombre, int parentId,
                                       Callback cb) {
  QJsonObject body;
  body[QStringLiteral("name")] = nombre.trimmed();
  if (parentId > 0)
    body[QStringLiteral("parent")] = parentId;
  enviarPeticion(QStringLiteral("POST"), QStringLiteral("products/categories"),
                 QueryParams(), body, std::move(cb));
}

// ── Marcas nativas (/wc/v3/products/brands) ──

void WooCommerceClient::listarMarcas(int pagina, int porPagina, Callback cb) {
  QueryParams params;
  params.append({QStringLiteral("page"), QString::number(qMax(1, pagina))});
  params.append(
      {QStringLiteral("per_page"), QString::number(qBound(1, porPagina, 100))});
  enviarPeticion(QStringLiteral("GET"), QStringLiteral("products/brands"),
                 params, QJsonObject(), std::move(cb));
}

void WooCommerceClient::listarTodasLasMarcas(
    std::function<void(bool ok, const QJsonArray &marcas,
                       const QString &error)> cb) {
  auto acumulado = std::make_shared<QJsonArray>();
  descargarPaginaMarcas(1, acumulado, std::move(cb));
}

void WooCommerceClient::descargarPaginaMarcas(
    int pagina, std::shared_ptr<QJsonArray> acumulado,
    std::function<void(bool ok, const QJsonArray &marcas,
                       const QString &error)> cb) {
  constexpr int kMaxPaginasMarcas = 20;
  constexpr int kPorPagina = 100;

  QPointer<WooCommerceClient> self(this);
  listarMarcas(
      pagina, kPorPagina,
      [self, pagina, acumulado, cb](const WooCommerceRespuesta &resp) {
        if (!self)
          return;
        if (!resp.ok) {
          if (cb)
            cb(false, QJsonArray(), resp.error);
          return;
        }
        const QJsonArray lote = resp.json.array();
        for (const QJsonValue &v : lote) {
          acumulado->append(v);
        }

        const bool hayMasPorHeader =
            (resp.totalPaginas > 0 && pagina < resp.totalPaginas);
        const bool hayMasPorTamano =
            (resp.totalPaginas <= 0 && lote.size() == kPorPagina);
        if (hayMasPorHeader || hayMasPorTamano) {
          if (pagina < kMaxPaginasMarcas) {
            self->descargarPaginaMarcas(pagina + 1, acumulado, cb);
            return;
          }
          if (cb) {
            cb(false, QJsonArray(),
               tr("Descarga de marcas truncada: se alcanzó el límite de %1 páginas.")
                   .arg(kMaxPaginasMarcas));
          }
          return;
        }

        if (cb)
          cb(true, *acumulado, QString());
      });
}

void WooCommerceClient::crearMarca(const QString &nombre, Callback cb) {
  QJsonObject body;
  body[QStringLiteral("name")] = nombre.trimmed();
  enviarPeticion(QStringLiteral("POST"), QStringLiteral("products/brands"),
                 QueryParams(), body, std::move(cb));
}

// ── Etiquetas de producto (/wc/v3/products/tags) ──

void WooCommerceClient::listarTags(int pagina, int porPagina, Callback cb) {
  QueryParams params;
  params.append({QStringLiteral("page"), QString::number(qMax(1, pagina))});
  params.append(
      {QStringLiteral("per_page"), QString::number(qBound(1, porPagina, 100))});
  enviarPeticion(QStringLiteral("GET"), QStringLiteral("products/tags"),
                 params, QJsonObject(), std::move(cb));
}

void WooCommerceClient::listarTodasLasTags(
    std::function<void(bool ok, const QJsonArray &tags,
                       const QString &error)> cb) {
  auto acumulado = std::make_shared<QJsonArray>();
  descargarPaginaTags(1, acumulado, std::move(cb));
}

void WooCommerceClient::descargarPaginaTags(
    int pagina, std::shared_ptr<QJsonArray> acumulado,
    std::function<void(bool ok, const QJsonArray &tags,
                       const QString &error)> cb) {
  constexpr int kMaxPaginasTags = 20;
  constexpr int kPorPagina = 100;

  QPointer<WooCommerceClient> self(this);
  listarTags(
      pagina, kPorPagina,
      [self, pagina, acumulado, cb](const WooCommerceRespuesta &resp) {
        if (!self)
          return;
        if (!resp.ok) {
          if (cb)
            cb(false, QJsonArray(), resp.error);
          return;
        }
        const QJsonArray lote = resp.json.array();
        for (const QJsonValue &v : lote) {
          acumulado->append(v);
        }

        const bool hayMasPorHeader =
            (resp.totalPaginas > 0 && pagina < resp.totalPaginas);
        const bool hayMasPorTamano =
            (resp.totalPaginas <= 0 && lote.size() == kPorPagina);
        if (hayMasPorHeader || hayMasPorTamano) {
          if (pagina < kMaxPaginasTags) {
            self->descargarPaginaTags(pagina + 1, acumulado, cb);
            return;
          }
          if (cb) {
            cb(false, QJsonArray(),
               tr("Descarga de etiquetas truncada: se alcanzó el límite de %1 páginas.")
                   .arg(kMaxPaginasTags));
          }
          return;
        }

        if (cb)
          cb(true, *acumulado, QString());
      });
}

void WooCommerceClient::crearTag(const QString &nombre, const QString &slug,
                                 Callback cb) {
  QJsonObject body;
  body[QStringLiteral("name")] = nombre.trimmed();
  if (!slug.trimmed().isEmpty())
    body[QStringLiteral("slug")] = slug.trimmed();
  enviarPeticion(QStringLiteral("POST"), QStringLiteral("products/tags"),
                 QueryParams(), body, std::move(cb));
}

void WooCommerceClient::actualizarTag(int tagId, const QString &nombre,
                                      const QString &slug, Callback cb) {
  QJsonObject body;
  body[QStringLiteral("name")] = nombre.trimmed();
  if (!slug.trimmed().isEmpty())
    body[QStringLiteral("slug")] = slug.trimmed();
  enviarPeticion(QStringLiteral("PUT"),
                 QStringLiteral("products/tags/%1").arg(tagId), QueryParams(),
                 body, std::move(cb));
}

void WooCommerceClient::eliminarTag(int tagId, Callback cb) {
  QueryParams params;
  params.append({QStringLiteral("force"), QStringLiteral("true")});
  enviarPeticion(QStringLiteral("DELETE"),
                 QStringLiteral("products/tags/%1").arg(tagId), params,
                 QJsonObject(), std::move(cb));
}

void WooCommerceClient::resolverMarcaWoo(
    const QString &nombreMarca, std::function<void(int wcBrandId)> cb) {
  const QString nombreLimpio = nombreMarca.trimmed();
  const QString clave = nombreLimpio.toLower();
  if (nombreLimpio.isEmpty() || clave == QLatin1String("sin fabricante") ||
      m_marcasApiNoDisponible) {
    if (cb)
      cb(0);
    return;
  }

  if (m_cacheMarcas.contains(clave)) {
    if (cb)
      cb(m_cacheMarcas.value(clave));
    return;
  }

  QPointer<WooCommerceClient> self(this);
  auto crearSiNoExiste = [self, nombreLimpio, clave, cb]() {
    if (!self)
      return;
    if (self->m_cacheMarcas.contains(clave)) {
      if (cb)
        cb(self->m_cacheMarcas.value(clave));
      return;
    }
    self->crearMarca(
        nombreLimpio,
        [self, nombreLimpio, clave, cb](const WooCommerceRespuesta &resp) {
          if (!self)
            return;
          if (resp.ok) {
            const int newId =
                resp.json.object().value(QStringLiteral("id")).toInt();
            if (newId > 0) {
              self->m_cacheMarcas.insert(clave, newId);
              if (cb)
                cb(newId);
              return;
            }
          } else {
            // Si el término ya existe en WooCommerce, intentar extraer resource_id
            const QJsonObject dataObj =
                resp.json.object().value(QStringLiteral("data")).toObject();
            const int existingId =
                dataObj.value(QStringLiteral("resource_id")).toInt();
            if (existingId > 0) {
              self->m_cacheMarcas.insert(clave, existingId);
              if (cb)
                cb(existingId);
              return;
            }
            if (resp.httpStatus == 404) {
              self->m_marcasApiNoDisponible = true;
            }
            qWarning() << "No se pudo crear la marca WooCommerce" << nombreLimpio
                       << ":" << resp.error;
          }
          if (cb)
            cb(0);
        });
  };

  if (m_marcasCargadas) {
    crearSiNoExiste();
    return;
  }

  listarTodasLasMarcas(
      [self, crearSiNoExiste, cb](bool ok, const QJsonArray &marcas,
                                  const QString &error) {
        if (!self)
          return;
        if (!ok) {
          // No bloquear la publicación del producto si la API de marcas no responde
          self->m_marcasApiNoDisponible = true;
          qWarning() << "No se pudieron listar las marcas WooCommerce:" << error;
          if (cb)
            cb(0);
          return;
        }
        self->m_marcasCargadas = true;
        for (const QJsonValue &v : marcas) {
          const QJsonObject obj = v.toObject();
          const int id = obj.value(QStringLiteral("id")).toInt();
          const QString n =
              obj.value(QStringLiteral("name")).toString().trimmed().toLower();
          if (id > 0 && !n.isEmpty()) {
            self->m_cacheMarcas.insert(n, id);
          }
        }
        crearSiNoExiste();
      });
}

QString WooCommerceClient::mapearClaseIvaWoo(int iva) {
  if (iva == 0)
    return QStringLiteral("zero-rate");
  if (iva > 0 && iva <= 5)
    return QStringLiteral("tasa-superreducida");
  if (iva > 5 && iva <= 14)
    return QStringLiteral("reduced-rate");
  return QString(); // Tasa estándar (21%)
}

bool WooCommerceClient::esGtinValido(const QString &cod) {
  static const QRegularExpression reGtin(QStringLiteral("^\\d{8}$|^\\d{12,14}$"));
  return reGtin.match(cod.trimmed()).hasMatch();
}

QString WooCommerceClient::limpiarTituloWeb(const QString &titulo) {
  QString out = titulo.trimmed();
  if (out.isEmpty())
    return out;

  struct ReglaAbrev {
    QRegularExpression regex;
    const char *reemplazo;
  };
  static const QVector<ReglaAbrev> reglas = {
      {QRegularExpression(QStringLiteral("(\\d)\\s*(?:cap|c)\\.(?=\\s|$)"),
                          QRegularExpression::CaseInsensitiveOption),
       "\\1 cápsulas"},
      {QRegularExpression(QStringLiteral("(\\d)\\s*v\\.(?=\\s|$)"),
                          QRegularExpression::CaseInsensitiveOption),
       "\\1 viales"},
      {QRegularExpression(QStringLiteral("(\\d)\\s*(?:sob|s)\\.(?=\\s|$)"),
                          QRegularExpression::CaseInsensitiveOption),
       "\\1 sobres"},
      {QRegularExpression(QStringLiteral("(\\d)\\s*p\\.(?=\\s|$)"),
                          QRegularExpression::CaseInsensitiveOption),
       "\\1 perlas"},
      {QRegularExpression(QStringLiteral("(\\d)\\s*comp\\.(?=\\s|$)"),
                          QRegularExpression::CaseInsensitiveOption),
       "\\1 comprimidos"},
      {QRegularExpression(QStringLiteral("(\\d)\\s*ml\\.(?=\\s|$)"),
                          QRegularExpression::CaseInsensitiveOption),
       "\\1 ml"},
      {QRegularExpression(QStringLiteral("(\\d)\\s*gr\\.(?=\\s|$)"),
                          QRegularExpression::CaseInsensitiveOption),
       "\\1 g"},
  };
  for (const auto &r : reglas) {
    out.replace(r.regex, QString::fromUtf8(r.reemplazo));
  }
  return out;
}

QString WooCommerceClient::limpiarHtmlDescripcion(const QString &html) {
  QString s = html.trimmed();
  if (s.isEmpty())
    return QString();

  // Si no parece contener etiquetas HTML, devolver el texto plano tal cual
  if (!s.contains(QLatin1Char('<')) || !s.contains(QLatin1Char('>'))) {
    return s;
  }

  // Extraer solo el contenido de <body> si proviene de QTextEdit::toHtml()
  static const QRegularExpression reBody(
      QStringLiteral("<body[^>]*>(.*)</body>"),
      QRegularExpression::CaseInsensitiveOption |
          QRegularExpression::DotMatchesEverythingOption);
  const QRegularExpressionMatch mBody = reBody.match(s);
  if (mBody.hasMatch()) {
    s = mBody.captured(1);
  }

  // Eliminar <!DOCTYPE>, <head>...</head>, <style>...</style> y <script>...</script>
  static const QRegularExpression reDoctype(
      QStringLiteral("<!DOCTYPE[^>]*>"),
      QRegularExpression::CaseInsensitiveOption);
  static const QRegularExpression reHead(
      QStringLiteral("<head\\b[^>]*>.*?</head>"),
      QRegularExpression::CaseInsensitiveOption |
          QRegularExpression::DotMatchesEverythingOption);
  static const QRegularExpression reStyle(
      QStringLiteral("<style\\b[^>]*>.*?</style>"),
      QRegularExpression::CaseInsensitiveOption |
          QRegularExpression::DotMatchesEverythingOption);
  static const QRegularExpression reScript(
      QStringLiteral("<script\\b[^>]*>.*?</script>"),
      QRegularExpression::CaseInsensitiveOption |
          QRegularExpression::DotMatchesEverythingOption);
  s.remove(reDoctype);
  s.remove(reHead);
  s.remove(reStyle);
  s.remove(reScript);

  // Normalizar <b>/<i> a <strong>/<em>
  static const QRegularExpression reBOpen(
      QStringLiteral("<b(\\s+[^>]*)?>"),
      QRegularExpression::CaseInsensitiveOption);
  static const QRegularExpression reBClose(
      QStringLiteral("</b>"), QRegularExpression::CaseInsensitiveOption);
  static const QRegularExpression reIOpen(
      QStringLiteral("<i(\\s+[^>]*)?>"),
      QRegularExpression::CaseInsensitiveOption);
  static const QRegularExpression reIClose(
      QStringLiteral("</i>"), QRegularExpression::CaseInsensitiveOption);
  s.replace(reBOpen, QStringLiteral("<strong>"));
  s.replace(reBClose, QStringLiteral("</strong>"));
  s.replace(reIOpen, QStringLiteral("<em>"));
  s.replace(reIClose, QStringLiteral("</em>"));

  // Conservar únicamente las etiquetas permitidas y descartar cualquier otra
  static const QRegularExpression reCualquierTag(
      QStringLiteral("</?([a-zA-Z0-9]+)(?:\\s+[^>]*)?>"));
  QString limpia;
  limpia.reserve(s.size());
  int lastPos = 0;
  auto it = reCualquierTag.globalMatch(s);
  while (it.hasNext()) {
    const QRegularExpressionMatch m = it.next();
    limpia.append(s.mid(lastPos, m.capturedStart() - lastPos));
    const QString fullTag = m.captured(0);
    const QString tagName = m.captured(1).toLower();
    if (tagName == QLatin1String("p") || tagName == QLatin1String("strong") ||
        tagName == QLatin1String("em") || tagName == QLatin1String("ul") ||
        tagName == QLatin1String("li")) {
      const bool esCierre = fullTag.startsWith(QLatin1String("</"));
      limpia.append(esCierre ? QStringLiteral("</%1>").arg(tagName)
                             : QStringLiteral("<%1>").arg(tagName));
    } else if (tagName == QLatin1String("br")) {
      limpia.append(QStringLiteral("<br>"));
    }
    lastPos = m.capturedEnd();
  }
  limpia.append(s.mid(lastPos));
  return limpia.trimmed();
}

QString WooCommerceClient::calcularUnitPricingMeasure(
    const QString &formato, double cantFormato, const QString &descripcionTpv) {
  auto formatearNumero = [](double valor) -> QString {
    if (valor <= 0.0)
      return QString();
    // Usar punto decimal estándar de Google Merchant Center sin decimales superfluos
    if (qAbs(valor - qRound(valor)) < 1e-6) {
      return QString::number(qRound(valor));
    }
    QString s = QString::number(valor, 'f', 3);
    while (s.endsWith(QLatin1Char('0')))
      s.chop(1);
    if (s.endsWith(QLatin1Char('.')))
      s.chop(1);
    return s;
  };

  auto normalizarUnidad = [](const QString &unidadRaw) -> QString {
    QString u = unidadRaw.trimmed().toLower();
    while (u.endsWith(QLatin1Char('.')))
      u.chop(1);
    u = u.trimmed();
    if (u.isEmpty())
      return QString();

    // Unidades contables -> "ct" (estándar Google Merchant Center)
    static const QSet<QString> kUnidadesCt = {
        QStringLiteral("ct"),        QStringLiteral("c"),
        QStringLiteral("cap"),       QStringLiteral("caps"),
        QStringLiteral("capsula"),   QStringLiteral("capsulas"),
        QStringLiteral("cápsula"),   QStringLiteral("cápsulas"),
        QStringLiteral("comp"),      QStringLiteral("comps"),
        QStringLiteral("comprimido"),QStringLiteral("comprimidos"),
        QStringLiteral("tab"),       QStringLiteral("tabs"),
        QStringLiteral("tableta"),   QStringLiteral("tabletas"),
        QStringLiteral("perla"),     QStringLiteral("perlas"),
        QStringLiteral("p"),         QStringLiteral("sob"),
        QStringLiteral("sobres"),    QStringLiteral("sobre"),
        QStringLiteral("s"),         QStringLiteral("vial"),
        QStringLiteral("viales"),    QStringLiteral("v"),
        QStringLiteral("ampolla"),   QStringLiteral("ampollas"),
        QStringLiteral("stick"),     QStringLiteral("sticks"),
        QStringLiteral("gominola"),  QStringLiteral("gominolas"),
        QStringLiteral("bolsita"),   QStringLiteral("bolsitas"),
        QStringLiteral("infusion"),  QStringLiteral("infusiones"),
        QStringLiteral("infusión"),  QStringLiteral("unidad"),
        QStringLiteral("unidades"),  QStringLiteral("ud"),
        QStringLiteral("uds"),       QStringLiteral("parche"),
        QStringLiteral("parches"),   QStringLiteral("ovulo"),
        QStringLiteral("ovulos"),    QStringLiteral("óvulo"),
        QStringLiteral("óvulos"),    QStringLiteral("supositorio"),
        QStringLiteral("supositorios"), QStringLiteral("pastilla"),
        QStringLiteral("pastillas"), QStringLiteral("monodosis")};
    if (kUnidadesCt.contains(u))
      return QStringLiteral("ct");

    if (u == QLatin1String("g") || u == QLatin1String("gr") ||
        u == QLatin1String("grs") || u == QLatin1String("gramo") ||
        u == QLatin1String("gramos")) {
      return QStringLiteral("g");
    }
    if (u == QLatin1String("kg") || u == QLatin1String("kilo") ||
        u == QLatin1String("kilos") || u == QLatin1String("kilogramo") ||
        u == QLatin1String("kilogramos")) {
      return QStringLiteral("kg");
    }
    if (u == QLatin1String("ml") || u == QLatin1String("mililitro") ||
        u == QLatin1String("mililitros") || u == QLatin1String("cc")) {
      return QStringLiteral("ml");
    }
    if (u == QLatin1String("cl") || u == QLatin1String("centilitro") ||
        u == QLatin1String("centilitros")) {
      return QStringLiteral("cl");
    }
    if (u == QLatin1String("l") || u == QLatin1String("lt") ||
        u == QLatin1String("litro") || u == QLatin1String("litros")) {
      return QStringLiteral("l");
    }
    if (u == QLatin1String("mg") || u == QLatin1String("miligramo") ||
        u == QLatin1String("miligramos")) {
      return QStringLiteral("mg");
    }
    return QString();
  };

  // 1. Intentar primero con los campos estructurados de la ficha (cantformato + formato)
  if (cantFormato > 0.0) {
    const QString unidad = normalizarUnidad(formato);
    if (!unidad.isEmpty()) {
      return QStringLiteral("%1 %2").arg(formatearNumero(cantFormato), unidad);
    }
  }

  // 2. Respaldo: intentar extraer presentación del título (ej. "60 cápsulas", "300gr", "250 ml", "60c.")
  const QString titulo = descripcionTpv.trimmed();
  if (!titulo.isEmpty()) {
    static const QRegularExpression rePres(
        QStringLiteral(
            "(?:^|\\s)(\\d+(?:[.,]\\d+)?)\\s*"
            "(cápsulas?|capsulas?|caps?\\.?|comprimidos?|comps?\\.?|"
            "perlas?|sobres?|sob\\.?|viales?|ampollas?|sticks?|"
            "tabletas?|tabs?\\.?|gominolas?|bolsitas?|infusiones?|unidades?|uds\\.?|"
            "parches?|óvulos?|ovulos?|supositorios?|pastillas?|monodosis|"
            "kg|kilos?|ml|cl|grs?\\.?|gramos?|g|mg|litros?|lt|l|c\\.|v\\.|s\\.|p\\.)"
            "(?=\\s|$|[),;/])"),
        QRegularExpression::CaseInsensitiveOption);

    const QRegularExpressionMatch m = rePres.match(titulo);
    if (m.hasMatch()) {
      QString numStr = m.captured(1);
      numStr.replace(QLatin1Char(','), QLatin1Char('.'));
      bool ok = false;
      const double cant = numStr.toDouble(&ok);
      const QString unidad = normalizarUnidad(m.captured(2));
      if (ok && cant > 0.0 && !unidad.isEmpty()) {
        return QStringLiteral("%1 %2").arg(formatearNumero(cant), unidad);
      }
    }
  }

  return QString();
}

QStringList WooCommerceClient::detectarTerminosProhibidosUe(
    const QString &htmlOtexto) {
  QString texto = htmlOtexto.trimmed();
  if (texto.isEmpty())
    return QStringList();

  // Convertir HTML a texto plano preservando saltos de línea
  if (texto.contains(QLatin1Char('<')) && texto.contains(QLatin1Char('>'))) {
    QString htmlConSaltos = texto;
    static const QRegularExpression reBr(
        QStringLiteral("<br\\s*/?>"), QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression reFinBloque(
        QStringLiteral("</(?:p|div|li|h[1-6])>"),
        QRegularExpression::CaseInsensitiveOption);
    htmlConSaltos.replace(reBr, QStringLiteral("\n"));
    htmlConSaltos.replace(reFinBloque, QStringLiteral("\n"));
    QTextDocument doc;
    doc.setHtml(htmlConSaltos);
    texto = doc.toPlainText();
  }

  // Excluir el bloque de advertencias médicas de seguridad (precauciones, contraindicaciones, etc.)
  // para permitir siempre advertencias como "en tratamiento con anticoagulantes" o "dolor abdominal".
  static const QRegularExpression reSeccionSeguridad(
      QStringLiteral(
          "(?:^|\\n)\\s*(?:precauciones?|contraindicaciones?|advertencias?|"
          "interacciones?)(?:\\s+(?:de\\s+uso|especiales|y\\s+advertencias))?\\s*:"),
      QRegularExpression::CaseInsensitiveOption);
  const QRegularExpressionMatch mSeg = reSeccionSeguridad.match(texto);
  if (mSeg.hasMatch()) {
    texto = texto.left(mSeg.capturedStart());
  }

  if (texto.trimmed().isEmpty())
    return QStringList();

  static const QRegularExpression reProhibidos(
      QStringLiteral(
          "\\b(tratar|tratamiento|curar|cura|curativo|prevenir|prevención|"
          "preventivo|enfermedad|enfermedades|infección|infecciones|dolor|"
          "dolores|inflamación|antiinflamatorio|ansiedad|depresión|"
          "hipertensión|hipotensión|osteoporosis|eczema|eccema|dermatitis|"
          "artritis|artrosis|diabetes|cáncer|tumor|asma|migraña|insomnio|"
          "cistitis|candidiasis|psoriasis|acné|patología|terapéutico|"
          "medicinal|remedio|sanar)\\b"),
      QRegularExpression::CaseInsensitiveOption |
          QRegularExpression::UseUnicodePropertiesOption);

  QStringList encontrados;
  QSet<QString> vistos;
  auto it = reProhibidos.globalMatch(texto);
  while (it.hasNext()) {
    const QString term = it.next().captured(1).toLower();
    if (!vistos.contains(term)) {
      vistos.insert(term);
      encontrados.append(term);
    }
  }
  return encontrados;
}

InfoResolucionImagen WooCommerceClient::verificarResolucionImagen(
    const QString &rutaArchivo) {
  InfoResolucionImagen info;
  if (rutaArchivo.trimmed().isEmpty() || !QFile::exists(rutaArchivo)) {
    info.aviso = tr("No se encontró el archivo de imagen local.");
    return info;
  }

  QImageReader reader(rutaArchivo);
  reader.setAutoTransform(true);
  QSize tam = reader.size();
  if (!tam.isValid() || tam.isEmpty()) {
    const QImage img = reader.read();
    if (!img.isNull()) {
      tam = img.size();
    }
  } else {
    // QImageReader::size() devuelve dimensiones sin rotar en algunos formatos;
    // intercambiar ancho/alto si la orientación EXIF rota 90°/270°
    const QImageIOHandler::Transformations t = reader.transformation();
    if (t & QImageIOHandler::TransformationRotate90) {
      tam.transpose();
    }
  }

  if (!tam.isValid() || tam.width() <= 0 || tam.height() <= 0) {
    info.aviso = tr("No se pudo leer la resolución de la imagen.");
    return info;
  }

  info.valida = true;
  info.ancho = tam.width();
  info.alto = tam.height();
  info.cumpleMinimoGmc = (info.ancho >= 500 && info.alto >= 500);
  info.cumpleRecomendadoGmc = (info.ancho >= 800 && info.alto >= 800);

  if (!info.cumpleMinimoGmc) {
    info.aviso =
        tr("Imagen de baja resolución (%1x%2 px). Google Merchant Center exige "
           "al menos 500x500 px (recomendado >= 800x800 px).")
            .arg(info.ancho)
            .arg(info.alto);
  } else if (!info.cumpleRecomendadoGmc) {
    info.aviso =
        tr("Resolución aceptable pero inferior a la recomendada (%1x%2 px; "
           "recomendado >= 800x800 px para Google Shopping).")
            .arg(info.ancho)
            .arg(info.alto);
  }
  return info;
}

QJsonObject WooCommerceClient::construirPayloadProducto(
    const QString &cod, const QString &descripcionTpv, const QString &notas,
    double pvp, int iva, int stockWeb, int familiaId, int wcCategoryId,
    const QString &fabricanteNombre, const DatosOnlineArticulo &online,
    bool publicar, const QString &updatedAtStr, AccionImagenWoo accionImagen,
    int wcMediaId, bool preciosConIva, const QString &formato,
    double cantFormato, int wcBrandId, ModoActualizacionWoo modo,
    const QList<int> &wcTagIds) {
  QJsonObject obj;
  const QString codLimpio = cod.trimmed();
  const bool esCompleto = (modo == ModoActualizacionWoo::Completo);

  // Campos de identidad, contenido y taxonomía: solo al crear o regenerar ficha completa
  if (esCompleto) {
    const QString nombre = online.nombreOnline.trimmed().isEmpty()
                               ? limpiarTituloWeb(descripcionTpv)
                               : online.nombreOnline.trimmed();
    obj[QStringLiteral("name")] = nombre;
    obj[QStringLiteral("sku")] = codLimpio;
    obj[QStringLiteral("type")] = QStringLiteral("simple");

    const QString descCruda = online.descripcionOnline.trimmed().isEmpty()
                                  ? notas
                                  : online.descripcionOnline;
    const QString descLimpia = limpiarHtmlDescripcion(descCruda);
    if (!descLimpia.isEmpty()) {
      obj[QStringLiteral("description")] = descLimpia;
    }
  }

  // GTIN para Google Merchant Center si el código es EAN-8, UPC-A, EAN-13 o GTIN-14
  const bool gtinValido = esGtinValido(codLimpio);
  if (gtinValido) {
    obj[QStringLiteral("global_unique_id")] = codLimpio;
  }

  // Estado y visibilidad (se sincronizan siempre)
  obj[QStringLiteral("status")] =
      publicar ? QStringLiteral("publish") : QStringLiteral("draft");
  obj[QStringLiteral("featured")] = online.destacadoOnline;

  // Precios, ofertas e impuestos (se sincronizan siempre)
  double precioBase = (online.precioOnline > 0.0) ? online.precioOnline : pvp;
  if (!preciosConIva && iva > 0) {
    precioBase = precioBase / (1.0 + (iva / 100.0));
  }
  obj[QStringLiteral("regular_price")] = QString::number(qMax(0.0, precioBase), 'f', 2);

  if (online.descuentoOnline > 0.0 && online.descuentoOnline < 100.0) {
    const double precioFinal = precioBase * (1.0 - (online.descuentoOnline / 100.0));
    obj[QStringLiteral("sale_price")] = QString::number(qMax(0.0, precioFinal), 'f', 2);
  } else {
    obj[QStringLiteral("sale_price")] = QStringLiteral("");
  }

  obj[QStringLiteral("date_on_sale_from")] = online.fechaInicioOferta.trimmed();
  obj[QStringLiteral("date_on_sale_to")] = online.fechaFinOferta.trimmed();

  obj[QStringLiteral("tax_status")] = QStringLiteral("taxable");
  obj[QStringLiteral("tax_class")] = mapearClaseIvaWoo(iva);

  // Stock (se sincroniza siempre)
  const int stockSeguro = qMax(0, stockWeb);
  obj[QStringLiteral("manage_stock")] = true;
  obj[QStringLiteral("stock_quantity")] = stockSeguro;
  obj[QStringLiteral("backorders")] =
      online.permitirSinStock ? QStringLiteral("yes") : QStringLiteral("no");
  obj[QStringLiteral("stock_status")] =
      (stockSeguro > 0)
          ? QStringLiteral("instock")
          : (online.permitirSinStock ? QStringLiteral("onbackorder")
                                     : QStringLiteral("outofstock"));

  if (esCompleto) {
    if (online.pesoGramos > 0) {
      obj[QStringLiteral("weight")] =
          QString::number(online.pesoGramos / 1000.0, 'f', 3);
    }

    if (wcCategoryId > 0) {
      QJsonArray cats;
      QJsonObject cat;
      cat[QStringLiteral("id")] = wcCategoryId;
      cats.append(cat);
      obj[QStringLiteral("categories")] = cats;
    }

    // Marca nativa de WooCommerce (/wc/v3/products/brands) para Google Merchant Center
    if (wcBrandId > 0) {
      QJsonArray brands;
      QJsonObject brand;
      brand[QStringLiteral("id")] = wcBrandId;
      brands.append(brand);
      obj[QStringLiteral("brands")] = brands;
    }

    // Gestión explícita de la imagen destacada del producto (solo en modo Completo)
    if (accionImagen == AccionImagenWoo::AsignarMediaId && wcMediaId > 0) {
      QJsonArray imgs;
      QJsonObject img;
      img[QStringLiteral("id")] = wcMediaId;
      imgs.append(img);
      obj[QStringLiteral("images")] = imgs;
    } else if (accionImagen == AccionImagenWoo::BorrarImagen) {
      obj[QStringLiteral("images")] = QJsonArray();
    }
  }

  // Etiquetas de producto (/wc/v3/products/tags): se envían tanto en modo Completo
  // como en Rutinario siempre que el producto tenga etiquetas web sincronizadas
  if (!wcTagIds.isEmpty()) {
    QJsonArray tags;
    for (int tagId : wcTagIds) {
      if (tagId > 0) {
        QJsonObject t;
        t[QStringLiteral("id")] = tagId;
        tags.append(t);
      }
    }
    if (!tags.isEmpty())
      obj[QStringLiteral("tags")] = tags;
  }

  // Metadatos compatibles con nutraactiva.com y Google for WooCommerce
  QJsonArray meta;
  auto addMeta = [&meta](const QString &key, const QString &val) {
    QJsonObject m;
    m[QStringLiteral("key")] = key;
    m[QStringLiteral("value")] = val;
    meta.append(m);
  };
  if (gtinValido) {
    addMeta(QStringLiteral("_wc_gla_gtin"), codLimpio);
  }
  const QString unitMeasure =
      calcularUnitPricingMeasure(formato, cantFormato, descripcionTpv);
  if (!unitMeasure.isEmpty()) {
    addMeta(QStringLiteral("_wc_gla_unit_pricing_measure"), unitMeasure);
  }
  if (esCompleto) {
    if (!fabricanteNombre.trimmed().isEmpty()) {
      addMeta(QStringLiteral("_nube_fabricante"), fabricanteNombre.trimmed());
    }
    if (familiaId > 0) {
      addMeta(QStringLiteral("_nube_familia_id"), QString::number(familiaId));
    }
    if (!formato.trimmed().isEmpty()) {
      addMeta(QStringLiteral("_nube_formato"), formato.trimmed());
    }
    if (cantFormato > 0.0) {
      addMeta(QStringLiteral("_nube_cantformato"),
              QString::number(cantFormato, 'g', 10));
    }
  }
  addMeta(QStringLiteral("_nube_descuento_online"),
          QString::number(online.descuentoOnline, 'f', 2));
  addMeta(QStringLiteral("_nube_solo_recogida_tienda"),
          online.soloRecogidaTienda ? QStringLiteral("1") : QStringLiteral("0"));
  addMeta(QStringLiteral("_nube_envio_frio"),
          online.envioFrio ? QStringLiteral("1") : QStringLiteral("0"));
  if (!updatedAtStr.trimmed().isEmpty()) {
    addMeta(QStringLiteral("_nube_updated_at"), updatedAtStr.trimmed());
  }
  obj[QStringLiteral("meta_data")] = meta;

  return obj;
}

QJsonObject WooCommerceClient::construirPayloadCliente(
    int idCliente, const QString &nombre, const QString &apellidos,
    const QString &direccion, const QString &cp, const QString &localidad,
    const QString &provincia, const QString &nif, const QString &telefono,
    const QString &mail, double descuento, const DatosOnlineCliente &online,
    const WooCommerceConfig &cfg) {
  QJsonObject obj;
  obj[QStringLiteral("email")] = mail.trimmed();
  obj[QStringLiteral("first_name")] = nombre.trimmed();
  obj[QStringLiteral("last_name")] = apellidos.trimmed();

  const QString paisBilling = online.pais.trimmed().isEmpty()
                                  ? cfg.paisDefecto
                                  : online.pais.trimmed().toUpper().left(2);
  QJsonObject billing;
  billing[QStringLiteral("first_name")] = nombre.trimmed();
  billing[QStringLiteral("last_name")] = apellidos.trimmed();
  billing[QStringLiteral("address_1")] = direccion.trimmed();
  billing[QStringLiteral("city")] = localidad.trimmed();
  billing[QStringLiteral("state")] = provincia.trimmed();
  billing[QStringLiteral("postcode")] = cp.trimmed();
  billing[QStringLiteral("country")] = paisBilling;
  billing[QStringLiteral("email")] = mail.trimmed();
  billing[QStringLiteral("phone")] = telefono.trimmed();
  obj[QStringLiteral("billing")] = billing;

  // Shipping: usar dirección alternativa si existe; si no, copiar billing
  QJsonObject shipping;
  if (!online.envioDireccion.trimmed().isEmpty()) {
    const QStringList partes =
        online.envioNombre.trimmed().split(QLatin1Char(' '), Qt::SkipEmptyParts);
    const QString shFirst = partes.isEmpty() ? nombre.trimmed() : partes.first();
    const QString shLast = partes.size() > 1 ? partes.mid(1).join(QLatin1Char(' ')) : QString();
    shipping[QStringLiteral("first_name")] = shFirst;
    shipping[QStringLiteral("last_name")] = shLast;
    shipping[QStringLiteral("address_1")] = online.envioDireccion.trimmed();
    shipping[QStringLiteral("city")] = online.envioLocalidad.trimmed();
    shipping[QStringLiteral("state")] = online.envioProvincia.trimmed();
    shipping[QStringLiteral("postcode")] = online.envioCp.trimmed();
    shipping[QStringLiteral("country")] =
        online.envioPais.trimmed().isEmpty()
            ? paisBilling
            : online.envioPais.trimmed().toUpper().left(2);
    shipping[QStringLiteral("phone")] =
        online.envioTelefono.trimmed().isEmpty()
            ? telefono.trimmed()
            : online.envioTelefono.trimmed();
  } else {
    shipping[QStringLiteral("first_name")] = nombre.trimmed();
    shipping[QStringLiteral("last_name")] = apellidos.trimmed();
    shipping[QStringLiteral("address_1")] = direccion.trimmed();
    shipping[QStringLiteral("city")] = localidad.trimmed();
    shipping[QStringLiteral("state")] = provincia.trimmed();
    shipping[QStringLiteral("postcode")] = cp.trimmed();
    shipping[QStringLiteral("country")] = paisBilling;
    shipping[QStringLiteral("phone")] = telefono.trimmed();
  }
  obj[QStringLiteral("shipping")] = shipping;

  if (cfg.guardarMetaClientes) {
    QJsonArray meta;
    QJsonObject mId;
    mId[QStringLiteral("key")] = QStringLiteral("tpv_id_cliente");
    mId[QStringLiteral("value")] = QString::number(idCliente);
    meta.append(mId);

    QJsonObject mNif;
    mNif[QStringLiteral("key")] = QStringLiteral("_billing_nif");
    mNif[QStringLiteral("value")] = nif.trimmed();
    meta.append(mNif);

    QJsonObject mDto;
    mDto[QStringLiteral("key")] = QStringLiteral("tpv_descuento");
    mDto[QStringLiteral("value")] = QString::number(descuento, 'f', 2);
    meta.append(mDto);

    obj[QStringLiteral("meta_data")] = meta;
  }

  return obj;
}

// ── Pedidos ──

void WooCommerceClient::listarPedidos(const QString &estado,
                                      const QString &fechaDesdeIso, int pagina,
                                      int porPagina, Callback cb) {
  QueryParams params;
  params.append({QStringLiteral("page"), QString::number(qMax(1, pagina))});
  params.append(
      {QStringLiteral("per_page"), QString::number(qBound(1, porPagina, 100))});
  if (!estado.trimmed().isEmpty() && estado != QLatin1String("any"))
    params.append({QStringLiteral("status"), estado.trimmed()});
  if (!fechaDesdeIso.trimmed().isEmpty())
    params.append({QStringLiteral("after"), fechaDesdeIso.trimmed()});
  enviarPeticion(QStringLiteral("GET"), QStringLiteral("orders"), params,
                 QJsonObject(), std::move(cb));
}

void WooCommerceClient::actualizarEstadoPedido(int orderId,
                                               const QString &nuevoEstado,
                                               Callback cb) {
  QJsonObject body;
  body[QStringLiteral("status")] = nuevoEstado.trimmed();
  enviarPeticion(QStringLiteral("PUT"),
                 QStringLiteral("orders/%1").arg(orderId), QueryParams(), body,
                 std::move(cb));
}

// ── Clientes ──

void WooCommerceClient::listarClientes(int pagina, int porPagina,
                                       const QString &busqueda,
                                       const QString &email, Callback cb) {
  QueryParams params;
  params.append({QStringLiteral("role"), QStringLiteral("customer")});
  params.append({QStringLiteral("page"), QString::number(qMax(1, pagina))});
  params.append(
      {QStringLiteral("per_page"), QString::number(qBound(1, porPagina, 100))});
  if (!busqueda.trimmed().isEmpty())
    params.append({QStringLiteral("search"), busqueda.trimmed()});
  if (!email.trimmed().isEmpty())
    params.append({QStringLiteral("email"), email.trimmed()});
  enviarPeticion(QStringLiteral("GET"), QStringLiteral("customers"), params,
                 QJsonObject(), std::move(cb));
}

void WooCommerceClient::listarTodosLosClientes(
    std::function<void(bool ok, const QJsonArray &clientes,
                       const QString &error)> cb) {
  auto acumulado = std::make_shared<QJsonArray>();
  descargarPaginaClientes(1, acumulado, std::move(cb));
}

void WooCommerceClient::descargarPaginaClientes(
    int pagina, std::shared_ptr<QJsonArray> acumulado,
    std::function<void(bool ok, const QJsonArray &clientes,
                       const QString &error)> cb) {
  constexpr int kMaxPaginasClientes = 50; // Límite de seguridad: 5.000 clientes
  constexpr int kPorPagina = 100;

  QPointer<WooCommerceClient> self(this);
  listarClientes(
      pagina, kPorPagina, QString(), QString(),
      [self, pagina, acumulado, cb](const WooCommerceRespuesta &resp) {
        if (!self)
          return;
        if (!resp.ok) {
          if (cb)
            cb(false, QJsonArray(), resp.error);
          return;
        }
        const QJsonArray lote = resp.json.array();
        for (const QJsonValue &v : lote) {
          acumulado->append(v);
        }

        const bool hayMasPorHeader =
            (resp.totalPaginas > 0 && pagina < resp.totalPaginas);
        const bool hayMasPorTamano =
            (resp.totalPaginas <= 0 && lote.size() == kPorPagina);
        if (hayMasPorHeader || hayMasPorTamano) {
          if (pagina < kMaxPaginasClientes) {
            self->descargarPaginaClientes(pagina + 1, acumulado, cb);
            return;
          }
          if (cb) {
            cb(false, QJsonArray(),
               tr("Descarga de clientes truncada: se alcanzó el límite de %1 páginas.")
                   .arg(kMaxPaginasClientes));
          }
          return;
        }

        if (cb)
          cb(true, *acumulado, QString());
      });
}

void WooCommerceClient::crearCliente(const QJsonObject &datosCliente,
                                     Callback cb) {
  enviarPeticion(QStringLiteral("POST"), QStringLiteral("customers"),
                 QueryParams(), datosCliente, std::move(cb));
}

void WooCommerceClient::actualizarCliente(int customerId,
                                          const QJsonObject &datosCliente,
                                          Callback cb) {
  enviarPeticion(QStringLiteral("PUT"),
                 QStringLiteral("customers/%1").arg(customerId), QueryParams(),
                 datosCliente, std::move(cb));
}

// ── Medios WordPress (/wp/v2) ──

/**
 * @brief Construye la URL final para WordPress REST API v2 según el modo de enlaces permanentes.
 *        Nunca incluye consumer_key/consumer_secret en query string.
 */
QUrl WooCommerceClient::construirUrlWpV2(const QString &endpoint,
                                          const QueryParams &params,
                                          bool usarRestRoute,
                                          QString *rutaUsadaOut) const {
  const QString base = normalizarUrlBase(m_config.urlTienda);
  QString ep = endpoint.trimmed();
  while (ep.startsWith(QLatin1Char('/')))
    ep.remove(0, 1);

  QUrl url;
  QUrlQuery query;

  if (usarRestRoute) {
    url = QUrl(base + QStringLiteral("/"));
    const QString rutaWp = ep.isEmpty()
                               ? QStringLiteral("/wp/v2")
                               : QStringLiteral("/wp/v2/") + ep;
    query.addQueryItem(QStringLiteral("rest_route"), rutaWp);
    if (rutaUsadaOut)
      *rutaUsadaOut = QStringLiteral("/?rest_route=/wp/v2");
  } else {
    const QString path = ep.isEmpty()
                             ? QStringLiteral("/wp-json/wp/v2")
                             : QStringLiteral("/wp-json/wp/v2/") + ep;
    url = QUrl(base + path);
    if (rutaUsadaOut)
      *rutaUsadaOut = QStringLiteral("/wp-json/wp/v2");
  }

  for (const auto &par : params) {
    if (!par.first.isEmpty())
      query.addQueryItem(par.first, par.second);
  }

  url.setQuery(query);
  return url;
}

/**
 * @brief Despachador HTTP/HTTPS asíncrono para WordPress REST API v2 con Application Password.
 *        Incluye la misma autodetección de /wp-json/wp/v2 vs /?rest_route=/wp/v2 que WooCommerce.
 */
void WooCommerceClient::enviarPeticionWpV2(
    const QString &metodo, const QString &endpoint, const QueryParams &params,
    const QByteArray &cuerpoBinario, const QString &contentType,
    const QString &contentDisposition, Callback cb, bool esReintentoAuto,
    bool forzarRestRoute) {
  if (!m_config.tieneCredencialesWpMedia()) {
    if (cb) {
      WooCommerceRespuesta resp;
      resp.error = tr(
          "Faltan credenciales de Medios WordPress (URL, Usuario WordPress o Contraseña de aplicación).");
      cb(resp);
    }
    return;
  }

  const bool usarRestRoute =
      esReintentoAuto ? forzarRestRoute : usarRestRouteActualmente();

  QString rutaUsada;
  const QUrl url = construirUrlWpV2(endpoint, params, usarRestRoute, &rutaUsada);
  if (!esUrlHttpsValida(url)) {
    if (cb) {
      WooCommerceRespuesta resp;
      resp.error = tr("La URL de la tienda online debe usar HTTPS y un dominio válido: %1")
                       .arg(m_config.urlTienda);
      cb(resp);
    }
    return;
  }

  const QString metodoUpper = metodo.toUpper();
  QNetworkRequest req(url);
  const int timeoutSeg = (metodoUpper == QLatin1String("POST") && !cuerpoBinario.isEmpty())
                             ? qMax(30, qBound(5, m_config.timeoutSegundos, 120))
                             : qBound(5, m_config.timeoutSegundos, 120);
  req.setTransferTimeout(timeoutSeg * 1000);
  req.setRawHeader("Accept", "application/json");
  req.setRawHeader("User-Agent", "TiendaTPV-WooCommerce/3.0");

  // WordPress muestra las Application Passwords separadas por espacios; los eliminamos al enviar Basic Auth
  const QString appPassLimpia =
      m_config.wpAppPassword.simplified().remove(QLatin1Char(' '));
  const QByteArray credenciales =
      (m_config.wpUsuario.trimmed() + QLatin1Char(':') + appPassLimpia).toUtf8();
  req.setRawHeader("Authorization",
                   QByteArrayLiteral("Basic ") + credenciales.toBase64());

  if (!contentType.isEmpty()) {
    req.setHeader(QNetworkRequest::ContentTypeHeader, contentType);
  }
  if (!contentDisposition.isEmpty()) {
    req.setRawHeader("Content-Disposition", contentDisposition.toUtf8());
  }

  QNetworkReply *reply = nullptr;
  if (metodoUpper == QLatin1String("GET")) {
    reply = m_nam.get(req);
  } else if (metodoUpper == QLatin1String("POST")) {
    reply = m_nam.post(req, cuerpoBinario);
  } else if (metodoUpper == QLatin1String("DELETE")) {
    reply = m_nam.deleteResource(req);
  } else {
    if (cb) {
      WooCommerceRespuesta resp;
      resp.error = tr("Método HTTP no soportado: %1").arg(metodo);
      cb(resp);
    }
    return;
  }

  QPointer<WooCommerceClient> self(this);
  connect(reply, &QNetworkReply::finished, this,
          [self, reply, metodoUpper, endpoint, params, cuerpoBinario,
           contentType, contentDisposition, cb, esReintentoAuto, usarRestRoute,
           rutaUsada]() {
            reply->deleteLater();
            if (!self)
              return;

            const int httpStatus =
                reply->attribute(QNetworkRequest::HttpStatusCodeAttribute)
                    .toInt();
            const QByteArray rawBody = reply->readAll();
            QJsonParseError parseError;
            const QJsonDocument doc =
                QJsonDocument::fromJson(rawBody, &parseError);

            // Autodetección de ruta WordPress simple (?rest_route=/wp/v2) si /wp-json/wp/v2 devuelve 404 HTML
            const bool es404DeRutaWp =
                (httpStatus == 404) &&
                (!doc.isObject() || !doc.object().contains(QLatin1String("code")));
            if (!esReintentoAuto &&
                self->m_config.modoApi == QLatin1String("auto") &&
                !usarRestRoute && es404DeRutaWp) {
              self->m_rutaDetectada = QStringLiteral("rest_route");
              self->enviarPeticionWpV2(metodoUpper, endpoint, params,
                                       cuerpoBinario, contentType,
                                       contentDisposition, cb, true, true);
              return;
            }

            WooCommerceRespuesta resp;
            resp.httpStatus = httpStatus;
            resp.rutaApiUsada = rutaUsada;
            resp.totalItems = leerCabeceraEntero(reply, "X-WP-Total");
            resp.totalPaginas = leerCabeceraEntero(reply, "X-WP-TotalPages");
            resp.json = doc;

            if (reply->error() == QNetworkReply::NoError &&
                httpStatus >= 200 && httpStatus < 300) {
              if (self->m_config.modoApi == QLatin1String("auto")) {
                self->m_rutaDetectada = usarRestRoute
                                            ? QStringLiteral("rest_route")
                                            : QStringLiteral("wp_json");
              }
              if (parseError.error == QJsonParseError::NoError) {
                resp.ok = true;
              } else {
                resp.ok = false;
                resp.error = tr("Respuesta JSON no válida desde WordPress: %1")
                                 .arg(parseError.errorString());
              }
            } else {
              resp.ok = false;
              resp.error =
                  construirMensajeError(reply, httpStatus, rawBody, doc);
            }

            if (cb)
              cb(resp);
          });
}

void WooCommerceClient::probarConexionWpMedia(Callback cb) {
  enviarPeticionWpV2(QStringLiteral("GET"), QStringLiteral("users/me"),
                     QueryParams(), QByteArray(), QString(), QString(),
                     std::move(cb));
}

void WooCommerceClient::subirImagenWp(const QString &rutaArchivo,
                                      const QString &nombreDestino,
                                      Callback cb) {
  constexpr qint64 kMaxBytesImagen = 15LL * 1024LL * 1024LL; // 15 MB

  QFile archivo(rutaArchivo);
  if (!archivo.exists()) {
    if (cb) {
      WooCommerceRespuesta resp;
      resp.error = tr("El archivo de imagen no existe: %1").arg(rutaArchivo);
      cb(resp);
    }
    return;
  }
  if (!archivo.open(QIODevice::ReadOnly)) {
    if (cb) {
      WooCommerceRespuesta resp;
      resp.error = tr("No se pudo abrir la imagen: %1").arg(archivo.errorString());
      cb(resp);
    }
    return;
  }
  const qint64 tam = archivo.size();
  if (tam <= 0) {
    if (cb) {
      WooCommerceRespuesta resp;
      resp.error = tr("El archivo de imagen está vacío.");
      cb(resp);
    }
    return;
  }
  if (tam > kMaxBytesImagen) {
    if (cb) {
      WooCommerceRespuesta resp;
      resp.error = tr("La imagen supera el límite máximo de 15 MB (%1 MB).")
                       .arg(tam / (1024.0 * 1024.0), 0, 'f', 1);
      cb(resp);
    }
    return;
  }

  const QByteArray bytesOriginales = archivo.readAll();
  archivo.close();

  // Detectar MIME de forma segura por extensión y con fallback de QMimeDatabase
  const QString ext = QFileInfo(rutaArchivo).suffix().toLower();
  QString mime;
  if (ext == QLatin1String("jpg") || ext == QLatin1String("jpeg")) {
    mime = QStringLiteral("image/jpeg");
  } else if (ext == QLatin1String("png")) {
    mime = QStringLiteral("image/png");
  } else if (ext == QLatin1String("webp")) {
    mime = QStringLiteral("image/webp");
  } else if (ext == QLatin1String("gif")) {
    mime = QStringLiteral("image/gif");
  } else {
    const QString detectado =
        QMimeDatabase().mimeTypeForFile(rutaArchivo).name();
    mime = detectado.startsWith(QLatin1String("image/"))
               ? detectado
               : QStringLiteral("image/jpeg");
  }

  // Optimización automática en memoria antes de subir a WordPress Media:
  // - Corrige orientación EXIF (setAutoTransform).
  // - Redimensiona proporcionalmente a un máximo de 1200x1200 px.
  // - Convierte a WebP (calidad 82) si el plugin de Qt6 está disponible, o
  //   a JPEG (calidad 85) sobre fondo blanco como alternativa.
  // - No modifica el archivo local ni altera articulos.foto en base de datos.
  QByteArray bytes = bytesOriginales;
  QString extDestinoFinal = ext;
  bool imagenConvertida = false;

  constexpr int kMaxDimensionPx = 1200;
  QBuffer bufEntrada;
  bufEntrada.setData(bytesOriginales);
  bufEntrada.open(QIODevice::ReadOnly);

  QImageReader reader(&bufEntrada);
  reader.setAutoTransform(true);
  const bool esGifAnimado =
      (ext == QLatin1String("gif") && reader.imageCount() > 1);
  const QImage imgOriginal = esGifAnimado ? QImage() : reader.read();

  if (!imgOriginal.isNull()) {
    const bool fueRedimensionada =
        (imgOriginal.width() > kMaxDimensionPx ||
         imgOriginal.height() > kMaxDimensionPx);
    QImage imgFinal = fueRedimensionada
                          ? imgOriginal.scaled(kMaxDimensionPx, kMaxDimensionPx,
                                               Qt::KeepAspectRatio,
                                               Qt::SmoothTransformation)
                          : imgOriginal;

    const bool soportaWebp =
        QImageWriter::supportedImageFormats().contains("webp");

    QByteArray bytesOptim;
    QBuffer bufSalida(&bytesOptim);
    bufSalida.open(QIODevice::WriteOnly);

    QString mimeOptim;
    QString extOptim;
    bool codificadoOk = false;

    if (soportaWebp) {
      QImageWriter writer(&bufSalida, "WEBP");
      writer.setQuality(82);
      codificadoOk = writer.write(imgFinal);
      mimeOptim = QStringLiteral("image/webp");
      extOptim = QStringLiteral("webp");
    } else {
      // Fallback a JPEG: aplanar canal alfa sobre blanco si existe
      if (imgFinal.hasAlphaChannel()) {
        QImage fondoBlanco(imgFinal.size(), QImage::Format_RGB32);
        fondoBlanco.fill(Qt::white);
        QPainter painter(&fondoBlanco);
        painter.drawImage(0, 0, imgFinal);
        painter.end();
        imgFinal = fondoBlanco;
      }
      QImageWriter writer(&bufSalida, "JPEG");
      writer.setQuality(85);
      codificadoOk = writer.write(imgFinal);
      mimeOptim = QStringLiteral("image/jpeg");
      extOptim = QStringLiteral("jpg");
    }
    bufSalida.close();

    // Usar la versión optimizada si se redimensionó, si reduce el tamaño real,
    // o si convierte a WebP sin aumentar significativamente el peso.
    const bool originalEraWebp = (ext == QLatin1String("webp"));
    if (codificadoOk && !bytesOptim.isEmpty() &&
        (fueRedimensionada ||
         bytesOptim.size() < bytesOriginales.size() ||
         (soportaWebp && !originalEraWebp &&
          bytesOptim.size() <= bytesOriginales.size()))) {
      bytes = bytesOptim;
      mime = mimeOptim;
      extDestinoFinal = extOptim;
      imagenConvertida = true;
    }
  }

  // Sanitizar nombre para cabecera Content-Disposition (solo ASCII seguro [A-Za-z0-9._-])
  QString nombreLimpio;
  const QString baseNom = nombreDestino.trimmed().isEmpty()
                              ? QFileInfo(rutaArchivo).fileName()
                              : nombreDestino.trimmed();
  nombreLimpio.reserve(baseNom.size());
  for (const QChar ch : baseNom) {
    const ushort u = ch.unicode();
    const bool esSeguro = (u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z') ||
                          (u >= '0' && u <= '9') || u == '.' || u == '_' ||
                          u == '-';
    nombreLimpio.append(esSeguro ? ch : QLatin1Char('_'));
  }
  if (nombreLimpio.isEmpty() || nombreLimpio == QLatin1String(".")) {
    nombreLimpio = QStringLiteral("producto.") +
                   (extDestinoFinal.isEmpty() ? QStringLiteral("jpg")
                                              : extDestinoFinal);
  } else if (imagenConvertida && !extDestinoFinal.isEmpty()) {
    // Ajustar la extensión del nombre enviado para que coincida con el formato final
    const int idxPunto = nombreLimpio.lastIndexOf(QLatin1Char('.'));
    if (idxPunto > 0) {
      nombreLimpio = nombreLimpio.left(idxPunto + 1) + extDestinoFinal;
    } else {
      nombreLimpio += QLatin1Char('.') + extDestinoFinal;
    }
  }

  const QString disposition =
      QStringLiteral("attachment; filename=\"%1\"").arg(nombreLimpio);

  enviarPeticionWpV2(QStringLiteral("POST"), QStringLiteral("media"),
                     QueryParams(), bytes, mime, disposition, std::move(cb));
}

void WooCommerceClient::eliminarImagenWp(int mediaId, Callback cb) {
  if (mediaId <= 0) {
    if (cb) {
      WooCommerceRespuesta resp;
      resp.error = tr("Identificador de medio WordPress no válido: %1").arg(mediaId);
      cb(resp);
    }
    return;
  }
  QueryParams params;
  params.append({QStringLiteral("force"), QStringLiteral("true")});
  enviarPeticionWpV2(QStringLiteral("DELETE"),
                     QStringLiteral("media/%1").arg(mediaId), params,
                     QByteArray(), QString(), QString(), std::move(cb));
}

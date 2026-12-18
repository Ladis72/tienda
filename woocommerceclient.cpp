#include "woocommerceclient.h"
#include "configuracion.h"

#include <QJsonParseError>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QSettings>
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
  const QString estadoPed =
      (cfg.estadoPedidoDefecto == QLatin1String("pending") ||
       cfg.estadoPedidoDefecto == QLatin1String("on-hold") ||
       cfg.estadoPedidoDefecto == QLatin1String("any"))
          ? cfg.estadoPedidoDefecto
          : QStringLiteral("processing");
  settings.setValue("estadoPedidoDefecto", estadoPed);
  settings.endGroup();
  settings.sync();
}

void WooCommerceClient::setConfiguracion(const WooCommerceConfig &cfg) {
  const QString urlAnterior = normalizarUrlBase(m_config.urlTienda);
  const QString urlNueva = normalizarUrlBase(cfg.urlTienda);
  if (urlAnterior != urlNueva || m_config.modoApi != cfg.modoApi) {
    // Reiniciar la autodetección de ruta si cambia el servidor o el modo elegido
    m_rutaDetectada.clear();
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
  if (!url.isValid()) {
    if (cb) {
      WooCommerceRespuesta resp;
      resp.error = tr("La URL de la tienda online no es válida: %1")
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

void WooCommerceClient::crearCategoria(const QString &nombre, int parentId,
                                       Callback cb) {
  QJsonObject body;
  body[QStringLiteral("name")] = nombre.trimmed();
  if (parentId > 0)
    body[QStringLiteral("parent")] = parentId;
  enviarPeticion(QStringLiteral("POST"), QStringLiteral("products/categories"),
                 QueryParams(), body, std::move(cb));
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
        if ((hayMasPorHeader || hayMasPorTamano) &&
            pagina < kMaxPaginasClientes) {
          self->descargarPaginaClientes(pagina + 1, acumulado, cb);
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

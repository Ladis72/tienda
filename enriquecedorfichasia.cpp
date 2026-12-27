#include "enriquecedorfichasia.h"
#include "gestoretiquetascatalogo.h"
#include "asistenteia.h"
#include "configuracion.h"
#include "woocommerceclient.h"

#include <QCoreApplication>
#include <QSettings>
#include <QUrl>
#include <QUrlQuery>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QRegularExpression>
#include <QTextDocument>
#include <QDebug>
#include <algorithm>

namespace {
// Palabras clave en español para puntuar la relevancia de composición y dosificación
const QStringList KEYWORDS_COMPOSICION = {
    "composici", "ingrediente", "por cápsula", "por capsula",
    "por comprimido", "por dosis", "modo de empleo", "posología",
    "dosis diaria", "información nutricional", "lista de ingredientes",
    "inci", "principios activos"
};
}

/**
 * @brief Constructor de la clase EnriquecedorFichasIA.
 * @param parent Objeto padre en el árbol de Qt.
 */
EnriquecedorFichasIA::EnriquecedorFichasIA(QObject *parent)
    : QObject(parent),
      m_netManager(new QNetworkAccessManager(this)),
      m_cancelado(false),
      m_pasoActual(0),
      m_openFactsPendientes(0),
      m_serperPendientes(0),
      m_paginasPendientes(0)
{
    // Cargar configuración de Ollama desde tienda.ini (escritura > global)
    QString iniPath = Configuracion::rutaIniLectura("Ollama/url");
    QSettings settings(iniPath, QSettings::IniFormat);
    settings.beginGroup("Ollama");
    m_baseUrlOllama = settings.value("url", "http://localhost:11434").toString().trimmed();
    if (m_baseUrlOllama.isEmpty()) {
        m_baseUrlOllama = "http://localhost:11434";
    }
    if (m_baseUrlOllama.endsWith("/")) {
        m_baseUrlOllama.chop(1);
    }
    settings.endGroup();

    // Obtener modelo de Ollama centralizado (vía AsistenteIA)
    m_modeloOllama = AsistenteIA::obtenerModeloCentralizado();

    // Cargar clave de Serper API y Tavily API
    m_apiKeySerper = obtenerClaveSerper();
    m_apiKeyTavily = obtenerClaveTavily();
}

EnriquecedorFichasIA::~EnriquecedorFichasIA()
{
    cancelar();
}

/**
 * @brief Obtiene la clave de Serper API guardada en tienda.ini o variables de entorno.
 */
QString EnriquecedorFichasIA::obtenerClaveSerper()
{
    // Intentar primero en sección [Serper] (escritura > global)
    QSettings settingsSerper(Configuracion::rutaIniLectura("Serper/apiKey"), QSettings::IniFormat);
    settingsSerper.beginGroup("Serper");
    QString key = settingsSerper.value("apiKey", "").toString().trimmed();
    settingsSerper.endGroup();

    // Si no está, buscar en [IA]
    if (key.isEmpty()) {
        QSettings settingsIA(Configuracion::rutaIniLectura("IA/serperKey"), QSettings::IniFormat);
        settingsIA.beginGroup("IA");
        key = settingsIA.value("serperKey", "").toString().trimmed();
        settingsIA.endGroup();
    }

    // Fallback a variable de entorno SERPER_KEY
    if (key.isEmpty()) {
        key = qEnvironmentVariable("SERPER_KEY").trimmed();
    }

    return key;
}

/**
 * @brief Guarda la clave de Serper API en tienda.ini de escritura.
 */
void EnriquecedorFichasIA::guardarClaveSerper(const QString &apiKey)
{
    QString iniPath = Configuracion::rutaIniEscritura();
    QSettings settings(iniPath, QSettings::IniFormat);
    settings.beginGroup("Serper");
    settings.setValue("apiKey", apiKey.trimmed());
    settings.endGroup();
    settings.sync();
}

/**
 * @brief Obtiene la clave de Tavily API guardada en tienda.ini o variables de entorno.
 */
QString EnriquecedorFichasIA::obtenerClaveTavily()
{
    // Intentar primero en sección [Tavily] (escritura > global)
    QSettings settingsTavily(Configuracion::rutaIniLectura("Tavily/apiKey"), QSettings::IniFormat);
    settingsTavily.beginGroup("Tavily");
    QString key = settingsTavily.value("apiKey", "").toString().trimmed();
    settingsTavily.endGroup();

    // Si no está, buscar en [IA]
    if (key.isEmpty()) {
        QSettings settingsIA(Configuracion::rutaIniLectura("IA/tavilyKey"), QSettings::IniFormat);
        settingsIA.beginGroup("IA");
        key = settingsIA.value("tavilyKey", "").toString().trimmed();
        settingsIA.endGroup();
    }

    // Fallback a variable de entorno TAVILY_KEY
    if (key.isEmpty()) {
        key = qEnvironmentVariable("TAVILY_KEY").trimmed();
    }

    return key;
}

/**
 * @brief Guarda la clave de Tavily API en tienda.ini de escritura.
 */
void EnriquecedorFichasIA::guardarClaveTavily(const QString &apiKey)
{
    QString iniPath = Configuracion::rutaIniEscritura();
    QSettings settings(iniPath, QSettings::IniFormat);
    settings.beginGroup("Tavily");
    settings.setValue("apiKey", apiKey.trimmed());
    settings.endGroup();
    settings.sync();
}

/**
 * @brief Cancela cualquier operación de red en curso.
 */
void EnriquecedorFichasIA::abortarRepliesActivos()
{
    const auto copia = m_repliesActivos;
    m_repliesActivos.clear();
    for (const QPointer<QNetworkReply> &r : copia) {
        if (r && r->isRunning()) {
            r->abort();
        }
    }
}

void EnriquecedorFichasIA::cancelar()
{
    m_cancelado = true;
    ++m_generacion;
    abortarRepliesActivos();
}

/**
 * @brief Inicia el pipeline completo de enriquecimiento para un artículo.
 */
void EnriquecedorFichasIA::procesarArticulo(const QString &ean,
                                            const QString &descripcion,
                                            const QString &fabricante,
                                            const QString &familia,
                                            const QString &formato,
                                            const QString &notasPrevias)
{
    ++m_generacion;
    abortarRepliesActivos();
    m_cancelado = false;
    m_ean = ean.trimmed();
    m_descripcion = descripcion.trimmed();
    m_fabricante = fabricante.trimmed();
    m_familia = familia.trimmed();
    m_formato = formato.trimmed();
    m_notasPrevias = notasPrevias.trimmed();
    m_fuentes.clear();
    m_pasoActual = 1;

    // Actualizar configuración en tiempo de ejecución
    m_modeloOllama = AsistenteIA::obtenerModeloCentralizado();
    m_apiKeySerper = obtenerClaveSerper();
    m_apiKeyTavily = obtenerClaveTavily();

    emit progreso(1, 5, tr("Consultando bases de datos de productos (Open Facts por EAN)..."));
    paso1_consultarOpenFacts();
}

/**
 * @brief Paso 1: Consulta Open Food Facts y Open Beauty Facts por EAN.
 */
void EnriquecedorFichasIA::paso1_consultarOpenFacts()
{
    if (m_cancelado) return;

    if (m_ean.isEmpty() || m_ean.length() < 8) {
        // Sin EAN válido, pasar directamente a la búsqueda web
        paso2_consultarSerper();
        return;
    }

    QStringList endpoints = {
        QString("https://world.openfoodfacts.org/api/v2/product/%1.json").arg(m_ean),
        QString("https://world.openbeautyfacts.org/api/v2/product/%1.json").arg(m_ean)
    };

    m_openFactsPendientes = endpoints.size();

    for (const QString &urlStr : endpoints) {
        QUrl url(urlStr);
        QNetworkRequest req(url);
        req.setHeader(QNetworkRequest::UserAgentHeader, "TiendaHerbolario/2.0 (Linux)");
        req.setTransferTimeout(10000); // 10 segundos timeout

        QNetworkReply *reply = m_netManager->get(req);
        m_repliesActivos.append(reply);
        const quint64 gen = m_generacion;
        bool esBeauty = urlStr.contains("openbeautyfacts");

        connect(reply, &QNetworkReply::finished, this, [this, reply, esBeauty, gen]() {
            reply->deleteLater();
            m_repliesActivos.removeAll(reply);
            if (m_cancelado || gen != m_generacion) {
                return;
            }
            m_openFactsPendientes--;

            if (reply->error() == QNetworkReply::NoError) {
                QByteArray data = reply->readAll();
                QJsonDocument doc = QJsonDocument::fromJson(data);
                if (doc.isObject()) {
                    QJsonObject root = doc.object();
                    if (root.value("status").toInt() == 1) {
                        QJsonObject prod = root.value("product").toObject();
                        QStringList campos;

                        auto agregarCampo = [&](const QString &clave, const QString &etiqueta) {
                            if (prod.contains(clave) && !prod.value(clave).toString().trimmed().isEmpty()) {
                                campos << QString("%1: %2").arg(etiqueta, prod.value(clave).toString().trimmed());
                            }
                        };

                        agregarCampo("product_name_es", "Nombre");
                        agregarCampo("product_name", "Nombre");
                        agregarCampo("generic_name_es", "Descripción genérica");
                        agregarCampo("brands", "Marca");
                        agregarCampo("quantity", "Cantidad");
                        agregarCampo("ingredients_text_es", "Ingredientes");
                        agregarCampo("ingredients_text", "Ingredientes");
                        agregarCampo("serving_size", "Porción/Dosis");
                        agregarCampo("allergens_text", "Alérgenos");

                        // Extraer cantidades detalladas y porcentajes de ingredientes si están estructurados
                        if (prod.contains("ingredients") && prod.value("ingredients").isArray()) {
                            QJsonArray ingsArr = prod.value("ingredients").toArray();
                            QStringList ingsDetallados;
                            for (const QJsonValue &iv : ingsArr) {
                                if (iv.isObject()) {
                                    QJsonObject io = iv.toObject();
                                    QString txt = io.value("text").toString().trimmed();
                                    QString q = io.value("quantity").toString().trimmed();
                                    if (q.isEmpty() && io.contains("percent_estimate")) {
                                        double pct = io.value("percent_estimate").toDouble();
                                        if (pct > 0.0) q = QString("%1%").arg(QString::number(pct, 'f', 1));
                                    }
                                    if (!txt.isEmpty()) {
                                        ingsDetallados << (q.isEmpty() ? txt : QString("%1 %2").arg(txt, q));
                                    }
                                }
                            }
                            if (!ingsDetallados.isEmpty()) {
                                campos << QString("Composición con cantidades por dosis: %1").arg(ingsDetallados.join(", "));
                            }
                        }

                        QString textoUnido = campos.join("\n");
                        if (textoUnido.length() >= 40) {
                            FuenteWeb f;
                            f.tipo = esBeauty ? "open_beauty_facts" : "open_food_facts";
                            f.url = QString("https://world.%1.org/product/%2")
                                        .arg(esBeauty ? "openbeautyfacts" : "openfoodfacts", m_ean);
                            f.titulo = prod.value("product_name").toString(QString("Open Facts %1").arg(m_ean));
                            f.texto = textoUnido;
                            f.oficial = false;
                            f.puntuacionKeywords = puntuacionKeywords(textoUnido);
                            m_fuentes.append(f);
                        }
                    }
                }
            }

            if (m_openFactsPendientes <= 0) {
                onOpenFactsTerminado();
            }
        });
    }
}

void EnriquecedorFichasIA::onOpenFactsTerminado()
{
    if (m_cancelado) return;
    paso2_consultarSerper();
}

/**
 * @brief Paso 2: Búsqueda en Google vía Serper API o Tavily API optimizada.
 */
void EnriquecedorFichasIA::paso2_consultarSerper()
{
    if (m_cancelado) return;

    QString base = limpiarTextoDesc(m_descripcion);
    if (base.isEmpty()) base = m_descripcion;

    QString slugFab = slugMarca(m_fabricante);
    QStringList fmts = extraerTokensFormato(m_descripcion);
    if (fmts.isEmpty() && !m_formato.isEmpty()) {
        fmts = extraerTokensFormato(m_formato);
    }

    // Generar consulta unificada optimizada
    QString consulta = base;
    // Si la descripción no contiene ya el nombre del fabricante, anteponerlo
    if (!m_fabricante.isEmpty() && m_fabricante != "0" && m_fabricante.toLower() != "fabricante desconocido") {
        if (!m_descripcion.contains(m_fabricante, Qt::CaseInsensitive)) {
            consulta = QString("%1 %2").arg(m_fabricante, base);
        }
    }
    if (!fmts.isEmpty()) {
        consulta += QString(" %1").arg(fmts.first());
    }
    consulta += " composición ingredientes dosis";
    consulta = consulta.simplified();

    // Si Serper no tiene clave válida o contiene espacios, usar Tavily si está disponible
    if (m_apiKeySerper.isEmpty() || m_apiKeySerper.contains(' ')) {
        if (!m_apiKeyTavily.isEmpty()) {
            qDebug() << "[EnriquecedorFichasIA] Usando Tavily API para búsqueda web.";
            consultarTavily(consulta, slugFab);
            return;
        }
        qDebug() << "[EnriquecedorFichasIA] Sin SERPER_KEY ni TAVILY_KEY, saltando búsqueda web.";
        paso3_descargarPaginasWeb();
        return;
    }

    emit progreso(2, 5, tr("Buscando fichas oficiales y composición en internet (Google Serper)..."));

    m_serperPendientes = 1;

    QUrl url("https://google.serper.dev/search");
    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    req.setRawHeader("X-API-KEY", m_apiKeySerper.toUtf8());
    req.setTransferTimeout(15000);

    QJsonObject body;
    body["q"] = consulta;
    body["gl"] = "es";
    body["hl"] = "es";
    body["num"] = 6;

    QByteArray jsonData = QJsonDocument(body).toJson();
    QNetworkReply *reply = m_netManager->post(req, jsonData);
    m_repliesActivos.append(reply);
    const quint64 gen = m_generacion;

    connect(reply, &QNetworkReply::finished, this, [this, reply, slugFab, consulta, gen]() {
        reply->deleteLater();
        m_repliesActivos.removeAll(reply);
        if (m_cancelado || gen != m_generacion) {
            return;
        }
        m_serperPendientes--;

        bool exitoSerper = false;
        if (reply->error() == QNetworkReply::NoError) {
            QByteArray data = reply->readAll();
            QJsonDocument doc = QJsonDocument::fromJson(data);
            if (doc.isObject()) {
                QJsonArray organic = doc.object().value("organic").toArray();
                for (const QJsonValue &val : organic) {
                    QJsonObject item = val.toObject();
                    QString link = item.value("link").toString().trimmed();
                    QString title = item.value("title").toString().trimmed();
                    QString snippet = item.value("snippet").toString().trimmed();

                    if (link.isEmpty() || title.isEmpty()) continue;

                    // Evitar URLs duplicadas
                    bool yaExiste = false;
                    for (const FuenteWeb &f : m_fuentes) {
                        if (f.url.compare(link, Qt::CaseInsensitive) == 0) {
                            yaExiste = true;
                            break;
                        }
                    }
                    if (yaExiste) continue;

                    QUrl urlObj(link);
                    QString host = urlObj.host().toLower();
                    bool oficial = (!slugFab.isEmpty() && host.contains(slugFab));

                    FuenteWeb f;
                    f.url = link;
                    f.titulo = title;
                    f.snippet = snippet;
                    // f.texto se deja vacío para que paso3_descargarPaginasWeb descargue y limpie el HTML completo
                    f.texto = "";
                    f.tipo = oficial ? "oficial" : "web";
                    f.oficial = oficial;
                    f.puntuacionKeywords = puntuacionKeywords(snippet);
                    m_fuentes.append(f);
                    exitoSerper = true;
                }
            }
        } else {
            qDebug() << "[EnriquecedorFichasIA] Error Serper:" << reply->errorString();
        }

        // Si Serper falló (403, timeout, etc.) o no devolvió resultados, y tenemos Tavily, hacer fallback automático
        if (!exitoSerper && !m_apiKeyTavily.isEmpty()) {
            qDebug() << "[EnriquecedorFichasIA] Fallback automático a Tavily API tras fallo o sin resultados en Serper.";
            consultarTavily(consulta, slugFab);
            return;
        }

        if (m_serperPendientes <= 0) {
            onSerperTerminado();
        }
    });
}

/**
 * @brief Consulta la API de Tavily Search para obtener fuentes y contenidos estructurados.
 */
void EnriquecedorFichasIA::consultarTavily(const QString &consulta, const QString &slugFab)
{
    if (m_cancelado) return;

    if (m_apiKeyTavily.isEmpty()) {
        onSerperTerminado();
        return;
    }

    emit progreso(2, 5, tr("Buscando fichas oficiales y composición en internet (Tavily)..."));

    QUrl url("https://api.tavily.com/search");
    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    req.setTransferTimeout(15000);

    QJsonObject body;
    body["api_key"] = m_apiKeyTavily;
    body["query"] = consulta;
    body["search_depth"] = "basic";
    body["max_results"] = 6;

    QByteArray jsonData = QJsonDocument(body).toJson();
    QNetworkReply *reply = m_netManager->post(req, jsonData);
    m_repliesActivos.append(reply);
    const quint64 gen = m_generacion;

    connect(reply, &QNetworkReply::finished, this, [this, reply, slugFab, gen]() {
        reply->deleteLater();
        m_repliesActivos.removeAll(reply);
        if (m_cancelado || gen != m_generacion) {
            return;
        }

        if (reply->error() == QNetworkReply::NoError) {
            QByteArray data = reply->readAll();
            QJsonDocument doc = QJsonDocument::fromJson(data);
            if (doc.isObject()) {
                QJsonArray results = doc.object().value("results").toArray();
                for (const QJsonValue &val : results) {
                    QJsonObject item = val.toObject();
                    QString link = item.value("url").toString().trimmed();
                    QString title = item.value("title").toString().trimmed();
                    QString snippet = item.value("content").toString().trimmed();

                    if (link.isEmpty() || title.isEmpty()) continue;

                    // Evitar duplicados
                    bool yaExiste = false;
                    for (const FuenteWeb &f : m_fuentes) {
                        if (f.url.compare(link, Qt::CaseInsensitive) == 0) {
                            yaExiste = true;
                            break;
                        }
                    }
                    if (yaExiste) continue;

                    QUrl urlObj(link);
                    QString host = urlObj.host().toLower();
                    bool oficial = (!slugFab.isEmpty() && host.contains(slugFab));

                    FuenteWeb f;
                    f.url = link;
                    f.titulo = title;
                    f.snippet = snippet;
                    f.texto = "";
                    f.tipo = oficial ? "oficial" : "web";
                    f.oficial = oficial;
                    f.puntuacionKeywords = puntuacionKeywords(snippet);
                    m_fuentes.append(f);
                }
            }
        } else {
            qDebug() << "[EnriquecedorFichasIA] Error Tavily:" << reply->errorString();
        }

        onSerperTerminado();
    });
}

void EnriquecedorFichasIA::onSerperTerminado()
{
    if (m_cancelado) return;
    paso3_descargarPaginasWeb();
}

/**
 * @brief Paso 3: Descarga y limpieza del contenido HTML de las fuentes más prometedoras.
 */
void EnriquecedorFichasIA::paso3_descargarPaginasWeb()
{
    if (m_cancelado) return;

    emit progreso(3, 5, tr("Descargando fichas técnicas y limpiando datos..."));

    // Ordenar fuentes dando prioridad a fichas oficiales y con mayor coincidencia de palabras clave
    std::sort(m_fuentes.begin(), m_fuentes.end(), [](const FuenteWeb &a, const FuenteWeb &b) {
        if (a.oficial != b.oficial) {
            return a.oficial > b.oficial;
        }
        return a.puntuacionKeywords > b.puntuacionKeywords;
    });

    // Seleccionar hasta 4 fuentes para descargar su texto completo
    QList<int> indicesParaDescargar;
    for (int i = 0; i < m_fuentes.size() && indicesParaDescargar.size() < 4; ++i) {
        if (m_fuentes[i].texto.isEmpty()) {
            indicesParaDescargar.append(i);
        }
    }

    if (indicesParaDescargar.isEmpty()) {
        paso4_extraerConOllama();
        return;
    }

    m_paginasPendientes = indicesParaDescargar.size();

    for (int idx : indicesParaDescargar) {
        QUrl url(m_fuentes[idx].url);
        QNetworkRequest req(url);
        req.setHeader(QNetworkRequest::UserAgentHeader,
                      "Mozilla/5.0 (X11; Linux x86_64; rv:126.0) Gecko/20100101 Firefox/126.0");
        req.setRawHeader("Accept-Language", "es-ES,es;q=0.9");
        req.setTransferTimeout(12000); // 12s máximo por web

        QNetworkReply *reply = m_netManager->get(req);
        m_repliesActivos.append(reply);
        const quint64 gen = m_generacion;
        connect(reply, &QNetworkReply::finished, this, [this, reply, idx, gen]() {
            m_repliesActivos.removeAll(reply);
            if (m_cancelado || gen != m_generacion) {
                reply->deleteLater();
                return;
            }
            onPaginaWebDescargada(reply, idx);
        });
    }
}

void EnriquecedorFichasIA::onPaginaWebDescargada(QNetworkReply *reply, int indiceFuente)
{
    reply->deleteLater();
    m_paginasPendientes--;

    if (indiceFuente >= 0 && indiceFuente < m_fuentes.size()) {
        if (reply->error() == QNetworkReply::NoError) {
            QByteArray htmlData = reply->readAll();
            QString htmlStr = QString::fromUtf8(htmlData);
            QString textoLimpio = limpiarHtml(htmlStr);

            if (textoLimpio.length() > 50) {
                m_fuentes[indiceFuente].texto = textoLimpio;
                m_fuentes[indiceFuente].puntuacionKeywords = puntuacionKeywords(textoLimpio);
            } else if (!m_fuentes[indiceFuente].snippet.isEmpty()) {
                m_fuentes[indiceFuente].texto = m_fuentes[indiceFuente].titulo + "\n" + m_fuentes[indiceFuente].snippet;
                m_fuentes[indiceFuente].tipo += "_snippet";
            }
        } else {
            // Si la web no se puede descargar, usar el snippet de Google
            if (!m_fuentes[indiceFuente].snippet.isEmpty()) {
                m_fuentes[indiceFuente].texto = m_fuentes[indiceFuente].titulo + "\n" + m_fuentes[indiceFuente].snippet;
                m_fuentes[indiceFuente].tipo += "_snippet";
            }
        }
    }

    if (m_paginasPendientes <= 0) {
        if (!m_cancelado) {
            paso4_extraerConOllama();
        }
    }
}

/**
 * @brief Paso 4: Extracción rigurosa anti-alucinación con Ollama (JSON estricto, temperature=0).
 */
void EnriquecedorFichasIA::paso4_extraerConOllama()
{
    if (m_cancelado) return;

    emit progreso(4, 5, tr("Analizando composición y redactando ficha técnica con IA (%1)...").arg(m_modeloOllama));

    // Filtrar fuentes con texto
    QList<FuenteWeb> fuentesConTexto;
    for (const FuenteWeb &f : m_fuentes) {
        if (!f.texto.trimmed().isEmpty()) {
            fuentesConTexto.append(f);
        }
    }

    if (fuentesConTexto.isEmpty()) {
        ResultadoFicha res;
        res.estado = "error";
        res.confianza = "baja";
        res.error = tr("No se encontraron fuentes de información fiables en internet ni en Open Facts.");
        emit finalizado(false, res);
        return;
    }

    // Ordenar fuentes por tokens de formato y oficialidad
    QStringList fmts = extraerTokensFormato(m_descripcion);
    for (FuenteWeb &f : fuentesConTexto) {
        f.puntuacionFormato = 0;
        for (const QString &fmt : fmts) {
            if (f.texto.contains(fmt, Qt::CaseInsensitive)) {
                f.puntuacionFormato++;
            }
        }
    }

    std::sort(fuentesConTexto.begin(), fuentesConTexto.end(), [](const FuenteWeb &a, const FuenteWeb &b) {
        if (a.puntuacionFormato != b.puntuacionFormato) {
            return a.puntuacionFormato > b.puntuacionFormato;
        }
        if (a.oficial != b.oficial) {
            return a.oficial > b.oficial;
        }
        return a.puntuacionKeywords > b.puntuacionKeywords;
    });

    // Guardar las fuentes ordenadas finales
    m_fuentes = fuentesConTexto;

    // Construir texto de las fuentes para el prompt (máximo 16.000 caracteres)
    QStringList bloquesFuentes;
    int maxFuentes = qMin(fuentesConTexto.size(), 4);
    for (int i = 0; i < maxFuentes; ++i) {
        const FuenteWeb &f = fuentesConTexto[i];
        bloquesFuentes << QString("--- FUENTE %1 [%2] %3 ---\n%4")
                              .arg(QString::number(i + 1), f.tipo, f.url, f.texto);
    }
    QString textoFuentes = bloquesFuentes.join("\n\n");
    if (textoFuentes.length() > 16000) {
        textoFuentes = textoFuentes.left(16000) + "\n[...texto recortado por longitud...]";
    }

    // Detectar si se trata de cosmética, higiene o accesorio frente a complemento alimenticio
    const bool esCosmetica = esCosmeticaOHigiene();
    const QString tipoProductoTxt =
        esCosmetica
            ? QStringLiteral("cosmética / higiene / accesorio de uso externo (Reglamento CE 1223/2009)")
            : QStringLiteral("complemento alimenticio o alimentación (Reglamentos CE 1924/2006 y UE 1169/2011)");

    // Prompt del sistema estricto anti-alucinación y conforme a normativa UE
    QString promptSistema =
        "Eres un redactor técnico farmacéutico y nutricional especializado en normativa europea "
        "(Reglamento CE 1924/2006, Reglamento UE 1169/2011 y Reglamento Cosmético CE 1223/2009). "
        "Te doy textos reales descargados de internet para una ficha de producto de tipo: " + tipoProductoTxt + ".\n"
        "DEBES extraer la información ÚNICAMENTE de ese texto. Reglas estrictas:\n"
        "- NUNCA inventes, infieras ni completes datos que no aparezcan literalmente en el texto.\n"
        "- Si un campo no aparece en el texto, devuelve null (no lo rellenes con tu conocimiento).\n"
        "- CUMPLIMIENTO LEGAL UE EN descripcion_general (MUY IMPORTANTE):\n"
        "  * PROHIBIDO atribuir propiedades de prevenir, tratar o curar enfermedades.\n"
        "  * PROHIBIDO usar términos terapéuticos o médicos como: 'tratar', 'tratamiento', 'curar', 'cura', "
        "'prevenir', 'prevención', 'enfermedad', 'infección', 'dolor', 'inflamación', 'antiinflamatorio', "
        "'ansiedad', 'depresión', 'hipertensión', 'osteoporosis', 'eczema', 'dermatitis', 'artritis', 'artrosis', "
        "'diabetes', 'cáncer', 'asma', 'migraña', 'insomnio', 'cistitis', 'candidiasis', 'psoriasis', 'acné', "
        "'patología', 'terapéutico', 'medicinal', 'remedio', 'sanar'.\n" +
        (esCosmetica
             ? QString(
                   "  * Al ser cosmética/higiene/accesorio, describe únicamente su función cosmética o externa "
                   "(cuidado, limpieza, hidratación, suavidad, higiene, bienestar externo) sin alegaciones médicas.\n")
             : QString(
                   "  * Al ser complemento alimenticio, usa únicamente declaraciones saludables autorizadas por la EFSA "
                   "o formulaciones prudentes de bienestar general (ej. 'apoyo nutricional para...', "
                   "'contribuye al funcionamiento normal de...').\n"
                   "  * NO añadas el aviso legal genérico del RD 1487/2009 (no sustituir una dieta variada, "
                   "no superar la dosis, mantener fuera del alcance de los niños), porque la web ya lo añade "
                   "automáticamente según la categoría del producto.\n")) +
        "  * Redáctalo de forma informativa y fluida (un párrafo claro de 3 a 5 frases).\n"
        "- INGREDIENTES (OBLIGATORIO): Lista de ingredientes con UN INGREDIENTE POR LÍNEA (sin poner 'null' si falta cantidad).\n"
        "- ALÉRGENOS (Reglamento UE 1169/2011): Extrae cualquier mención a alérgenos o 'puede contener trazas de...'. Si no constan, devuelve null.\n"
        "- INGREDIENTES ACTIVOS POR DOSIS DIARIA: Si el texto indica cantidades por dosis diaria/toma "
        "(ej. 'Por 2 cápsulas:', 'Por 1 vial:', 'Por dosis diaria recomendada:') con mg, g, mcg/µg, UI o %, "
        "INCLÚYELOS con un ingrediente activo por línea y su cifra exacta. Si no constan, devuelve null.\n"
        "- MODO DE EMPLEO / DOSIS DIARIA RECOMENDADA: Cómo se toma o aplica y la dosis diaria recomendada según la fuente.\n"
        "- PRECAUCIONES (EXCEPCIÓN DE SEGURIDAD): En este campo SÍ debes conservar literalmente las advertencias "
        "médicas de seguridad sobre interacciones, contraindicaciones, embarazo/lactancia o situaciones especiales "
        "(ej. 'Las personas en tratamiento con anticoagulantes deben consultar con un profesional', "
        "'No tomar si presenta dolor abdominal', 'Consultar en caso de enfermedades autoinmunes').\n"
        "- Responde SIEMPRE en español.\n"
        "- Devuelve exclusivamente un objeto JSON válido, sin comentarios ni texto extra.";

    // Lista cerrada de etiquetas existentes del catálogo para sugerencias sin duplicados
    QStringList nombresEtiquetasCatalogo;
    {
        const QString conn = (conf && !conf->getConexionLocal().isEmpty())
                                 ? conf->getConexionLocal()
                                 : QStringLiteral("DB");
        if (QSqlDatabase::contains(conn)) {
            QSqlDatabase db = QSqlDatabase::database(conn);
            const QList<EtiquetaCatalogo> todasEt =
                GestorEtiquetasCatalogo::listarEtiquetas(db);
            for (const EtiquetaCatalogo &et : todasEt) {
                nombresEtiquetasCatalogo.append(et.nombre);
            }
        }
    }
    QString bloqueEtiquetas;
    if (!nombresEtiquetasCatalogo.isEmpty()) {
        bloqueEtiquetas = QStringLiteral(
            "\nETIQUETAS EXISTENTES DEL CATÁLOGO (elige SOLO de esta lista, no inventes nuevas):\n%1\n")
            .arg(nombresEtiquetasCatalogo.join(QStringLiteral(", ")));
    }

    QString schemaHint =
        "\nFormato JSON obligatorio de salida:\n"
        "{\n"
        "  \"producto_detectado\": \"nombre del producto tal como aparece en el texto, o null\",\n"
        "  \"coincide\": true,\n"
        "  \"descripcion_general\": \"párrafo informativo de 3-5 frases SIN términos terapéuticos prohibidos ni atribuciones médicas, o null\",\n"
        "  \"ingredientes\": \"LISTA DE INGREDIENTES (uno por línea, sin poner 'null'), o null\",\n"
        "  \"alergenos\": \"alérgenos declarados o trazas según la fuente, o null\",\n"
        "  \"ingredientes_activos\": \"desglose por dosis diaria con cifras exactas (uno por línea, encabezado si consta), o null\",\n"
        "  \"modo_empleo\": \"modo de empleo y dosis diaria recomendada según la fuente, o null\",\n"
        "  \"precauciones\": \"advertencias de seguridad, contraindicaciones, interacciones y embarazo/lactancia literales, o null\",\n"
        "  \"etiquetas_sugeridas\": [\"solo nombres exactos de la lista de etiquetas existentes\"]\n"
        "}" + bloqueEtiquetas;

    QString promptUsuario = QString(
        "Producto buscado en el ERP: \"%1\" (fabricante: %2, familia: %3).\n"
        "Tipo normativo detectado: %4.\n"
        "Formato/medida indicado en el ERP: %5.\n\n"
        "Texto de las fuentes descargadas:\n\n%6\n\n"
        "Extrae los campos. REQUISITOS CLAVE:\n"
        "1) Usa SOLO el texto de las fuentes descargadas.\n"
        "2) descripcion_general: 3 a 5 frases prudentes y conformes a la normativa UE. PROHIBIDO usar palabras como "
        "'tratar', 'tratamiento', 'curar', 'prevenir', 'enfermedad', 'infección', 'dolor', 'inflamación', 'ansiedad', "
        "'hipertensión', 'osteoporosis', 'eczema' o 'dermatitis' en este campo.\n"
        "3) ingredientes e ingredientes_activos: UN ELEMENTO POR LÍNEA con las cifras exactas (mg, g, %, mcg, UI) "
        "cuando aparezcan en la fuente. NUNCA escribas la palabra 'null'.\n"
        "4) precauciones: conserva íntegras las advertencias médicas de seguridad sobre interacciones o contraindicaciones.\n"
        "5) COMPRUEBA EL FORMATO: si la fuente describe otra presentación distinta, pon coincide=false.\n"
        "6) Si trata de otro producto, indícalo en producto_detectado y coincide=false.\n%7")
        .arg(m_descripcion,
             m_fabricante.isEmpty() ? "desconocido" : m_fabricante,
             m_familia.isEmpty() ? "sin familia" : m_familia,
             tipoProductoTxt,
             fmts.isEmpty() ? "no indicado" : fmts.join(", "),
             textoFuentes,
             schemaHint);

    QJsonObject msgSystem;
    msgSystem["role"] = "system";
    msgSystem["content"] = promptSistema;

    QJsonObject msgUser;
    msgUser["role"] = "user";
    msgUser["content"] = promptUsuario;

    QJsonArray messages;
    messages.append(msgSystem);
    messages.append(msgUser);

    QJsonObject payload;
    payload["model"] = m_modeloOllama;
    payload["messages"] = messages;
    payload["stream"] = false;
    payload["format"] = "json";
    payload["keep_alive"] = "24h";

    QJsonObject options;
    options["temperature"] = 0.0; // Determinista, cero creatividad
    options["num_predict"] = 1500;
    options["num_ctx"] = AsistenteIA::obtenerNumCtxCentralizado();
    payload["options"] = options;

    QUrl url(m_baseUrlOllama + "/api/chat");
    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    req.setTransferTimeout(180000); // 3 minutos timeout

    QNetworkReply *reply = m_netManager->post(req, QJsonDocument(payload).toJson());
    m_repliesActivos.append(reply);
    const quint64 gen = m_generacion;
    connect(reply, &QNetworkReply::finished, this, [this, reply, gen]() {
        m_repliesActivos.removeAll(reply);
        if (m_cancelado || gen != m_generacion) {
            reply->deleteLater();
            return;
        }
        onOllamaTerminado(reply);
    });
}

void EnriquecedorFichasIA::onOllamaTerminado(QNetworkReply *reply)
{
    reply->deleteLater();

    if (m_cancelado) return;

    if (reply->error() != QNetworkReply::NoError) {
        ResultadoFicha res;
        res.estado = "error";
        res.confianza = "baja";
        res.error = tr("Error de conexión con Ollama (%1): %2").arg(m_baseUrlOllama, reply->errorString());
        emit finalizado(false, res);
        return;
    }

    QByteArray data = reply->readAll();
    QJsonDocument doc = QJsonDocument::fromJson(data);
    if (!doc.isObject()) {
        ResultadoFicha res;
        res.estado = "error";
        res.error = tr("Respuesta inválida devuelta por Ollama.");
        emit finalizado(false, res);
        return;
    }

    QJsonObject root = doc.object();
    QString contenidoRaw;
    if (root.contains("message")) {
        contenidoRaw = root.value("message").toObject().value("content").toString().trimmed();
    } else if (root.contains("response")) {
        contenidoRaw = root.value("response").toString().trimmed();
    }

    QJsonDocument jsonDoc = QJsonDocument::fromJson(contenidoRaw.toUtf8());
    if (!jsonDoc.isObject()) {
        // Si viene envuelto en markdown ```json ... ```
        QRegularExpression jsonBlockRe("```(?:json)?\\s*([\\s\\S]*?)\\s*```");
        QRegularExpressionMatch match = jsonBlockRe.match(contenidoRaw);
        if (match.hasMatch()) {
            jsonDoc = QJsonDocument::fromJson(match.captured(1).toUtf8());
        }
    }

    if (!jsonDoc.isObject()) {
        ResultadoFicha res;
        res.estado = "error";
        res.error = tr("La IA no devolvió un JSON estructurado válido:\n%1").arg(contenidoRaw);
        emit finalizado(false, res);
        return;
    }

    paso5_validarYFinalizar(jsonDoc.object());
}

/**
 * @brief Paso 5: Validación léxica algorítmica (token overlap) y formateo final.
 */
void EnriquecedorFichasIA::paso5_validarYFinalizar(const QJsonObject &jsonExtraccion)
{
    emit progreso(5, 5, tr("Validando exactitud de ingredientes y emitiendo ficha..."));

    auto extraerCampoTexto = [](const QJsonObject &obj, const QString &clave1, const QString &clave2 = QString(), bool conSaltos = false) -> QString {
        QJsonValue val = obj.contains(clave1) ? obj.value(clave1) : (clave2.isEmpty() ? QJsonValue() : obj.value(clave2));
        if (val.isArray()) {
            QStringList l;
            for (const QJsonValue &v : val.toArray()) {
                QString s = v.toString().trimmed();
                if (!s.isEmpty()) l << s;
            }
            return l.join(conSaltos ? "\n" : " ").trimmed();
        }
        return val.toString().trimmed();
    };

    auto limpiarNulosLista = [](QString texto) -> QString {
        if (texto.compare("null", Qt::CaseInsensitive) == 0) {
            return QString();
        }
        // Limpiar cualquier residuo de 'null' generado para ingredientes sin cantidad
        texto.replace(QRegularExpression(R"([:\s-]+\bnull\b(\s*(?:mg|g|mcg|µg|ml|%))?)", QRegularExpression::CaseInsensitiveOption), "");
        texto.replace(QRegularExpression(R"(\(\s*null\s*\))", QRegularExpression::CaseInsensitiveOption), "");
        texto.replace(QRegularExpression(R"(\bnull\b)", QRegularExpression::CaseInsensitiveOption), "");
        texto.replace(QRegularExpression(R"(:\s*(\n|$))"), "\n");
        return texto.trimmed();
    };

    ResultadoFicha res;
    res.productoDetectado = extraerCampoTexto(jsonExtraccion, "producto_detectado");
    res.coincide = jsonExtraccion.value("coincide").toBool(false);

    // Extraer campos nuevos (normativa UE) con fallback a nombres anteriores
    res.composicion = limpiarNulosLista(extraerCampoTexto(jsonExtraccion, "ingredientes", "composicion", true));
    res.ingredientesActivos = limpiarNulosLista(extraerCampoTexto(jsonExtraccion, "ingredientes_activos", QString(), true));
    res.alergenos = limpiarNulosLista(extraerCampoTexto(jsonExtraccion, "alergenos"));
    res.descripcion = extraerCampoTexto(jsonExtraccion, "descripcion_general", "indicacion");
    if (res.descripcion.isEmpty()) {
        res.descripcion = extraerCampoTexto(jsonExtraccion, "descripcion");
    }
    if (res.descripcion.compare("null", Qt::CaseInsensitive) == 0) {
        res.descripcion.clear();
    }
    res.modoEmpleo = extraerCampoTexto(jsonExtraccion, "modo_empleo", "posologia");
    if (res.modoEmpleo.compare("null", Qt::CaseInsensitive) == 0) {
        res.modoEmpleo.clear();
    }
    res.advertencias = extraerCampoTexto(jsonExtraccion, "precauciones", "contraindicaciones");
    if (res.advertencias.isEmpty()) {
        res.advertencias = extraerCampoTexto(jsonExtraccion, "advertencias");
    }
    if (res.advertencias.compare("null", Qt::CaseInsensitive) == 0) {
        res.advertencias.clear();
    }
    res.fuentes = m_fuentes;

    // Validar etiquetas sugeridas contra el catálogo existente (evita duplicados/alucinaciones)
    if (jsonExtraccion.value("etiquetas_sugeridas").isArray()) {
        const QString conn = (conf && !conf->getConexionLocal().isEmpty())
                                 ? conf->getConexionLocal()
                                 : QStringLiteral("DB");
        if (QSqlDatabase::contains(conn)) {
            QSqlDatabase db = QSqlDatabase::database(conn);
            QSet<QString> yaVistas;
            for (const QJsonValue &v : jsonExtraccion.value("etiquetas_sugeridas").toArray()) {
                const QString cand = v.toString().trimmed();
                if (cand.isEmpty())
                    continue;
                const CoincidenciaEtiqueta coinc =
                    GestorEtiquetasCatalogo::buscarCoincidencia(db, cand, QString(), 0.85);
                if (coinc.tipo != TipoCoincidenciaEtiqueta::Ninguna &&
                    !yaVistas.contains(coinc.etiqueta.uuid)) {
                    res.etiquetasSugeridas.append(coinc.etiqueta.nombre);
                    yaVistas.insert(coinc.etiqueta.uuid);
                }
            }
        }
    }

    // Extraer textos de las fuentes
    QStringList textosFuentes;
    bool hayOficial = false;
    for (const FuenteWeb &f : m_fuentes) {
        if (!f.texto.isEmpty()) {
            textosFuentes << f.texto;
        }
        if (f.oficial) {
            hayOficial = true;
        }
    }

    // Combinar ingredientes + ingredientes activos para el cálculo de exactitud léxica
    QString textoComposicionValidar = res.composicion;
    if (!res.ingredientesActivos.isEmpty()) {
        if (!textoComposicionValidar.isEmpty())
            textoComposicionValidar += "\n";
        textoComposicionValidar += res.ingredientesActivos;
    }

    // Calcular solapamiento léxico de tokens
    res.exactitud = calcularSolapamientoTokens(textoComposicionValidar, textosFuentes);

    // Comprobar si la descripción general contiene términos terapéuticos prohibidos por normativa UE
    const QStringList terminosProhibidos =
        WooCommerceClient::detectarTerminosProhibidosUe(res.descripcion);

    // Determinar estado de verificación
    if (m_fuentes.isEmpty() || textoComposicionValidar.isEmpty() || !res.coincide || res.productoDetectado.isEmpty()) {
        res.estado = "revisar";
        res.confianza = "baja";
    } else if (!terminosProhibidos.isEmpty()) {
        // Forzar revisión humana si la IA incluyó algún término terapéutico prohibido en la descripción
        res.estado = "revisar";
        res.confianza = "baja";
        qWarning() << "[EnriquecedorFichasIA] Términos terapéuticos UE detectados en descripción:"
                   << terminosProhibidos.join(", ");
    } else if (res.exactitud < 0.60) {
        // Si menos del 60% de los tokens de composición aparecen en las fuentes, marcar para revisión humana
        res.estado = "revisar";
        res.confianza = "baja";
    } else {
        res.estado = "ok";
        res.confianza = hayOficial ? "alta" : "media";
    }

    // Formatear en HTML estructurado
    res.htmlFormateado = formatearResultadoHtml(res);

    emit finalizado(true, res);
}

/**
 * @brief Extrae tokens de medidas o formatos (ej: 100ml, 230 comp, 14 viales, 100c, 300mcg).
 */
QStringList EnriquecedorFichasIA::extraerTokensFormato(const QString &texto) const
{
    QStringList tokens;
    QRegularExpression re(
        R"(\b\d+\s*(?:ml|l|cl|gr|g|kg|mg|mcg|µg|ug|t|tabs|caps?|cápsulas?|comps?|comprimidos?|uds|sobres?|viales?|ampollas?|perlas?|c)\b)",
        QRegularExpression::CaseInsensitiveOption);

    QRegularExpressionMatchIterator it = re.globalMatch(texto);
    while (it.hasNext()) {
        tokens << it.next().captured(0).trimmed();
    }
    return tokens;
}

QString EnriquecedorFichasIA::limpiarTextoDesc(const QString &desc) const
{
    QString d = desc;
    // Reemplazar puntos de separación no decimales por espacios
    d.replace(QRegularExpression(R"((?<!\d)\.|\.(?!\d))"), " ");
    QRegularExpression reUnit(
        R"(\b\d+\s*(?:ml|l|cl|gr|g|kg|mg|mcg|µg|ug|t|tabs|caps?|cápsulas?|comps?|comprimidos?|uds|sobres?|viales?|ampollas?|perlas?|c)\b)",
        QRegularExpression::CaseInsensitiveOption);
    d.replace(reUnit, " ");
    d = d.simplified();
    return d;
}

QString EnriquecedorFichasIA::slugMarca(const QString &marca) const
{
    QString s = marca.toLower();
    s.replace(QRegularExpression("[^a-z0-9]+"), "");
    return s;
}

int EnriquecedorFichasIA::puntuacionKeywords(const QString &texto) const
{
    QString t = texto.toLower();
    int score = 0;
    for (const QString &k : KEYWORDS_COMPOSICION) {
        if (t.contains(k)) {
            score++;
        }
    }
    return score;
}

/**
 * @brief Limpia el HTML eliminando scripts, estilos y etiquetas, retornando texto plano limpio.
 */
QString EnriquecedorFichasIA::limpiarHtml(const QString &htmlBruto) const
{
    QString h = htmlBruto;

    // Eliminar etiquetas de script, style, svg, noscript y comentarios HTML
    h.replace(QRegularExpression("<script[\\s\\S]*?</script>", QRegularExpression::CaseInsensitiveOption), " ");
    h.replace(QRegularExpression("<style[\\s\\S]*?</style>", QRegularExpression::CaseInsensitiveOption), " ");
    h.replace(QRegularExpression("<svg[\\s\\S]*?</svg>", QRegularExpression::CaseInsensitiveOption), " ");
    h.replace(QRegularExpression("<noscript[\\s\\S]*?</noscript>", QRegularExpression::CaseInsensitiveOption), " ");
    h.replace(QRegularExpression("<!--[\\s\\S]*?-->"), " ");

    // Preservar estructura de tablas y listas para que las cantidades no se peguen a los ingredientes
    h.replace(QRegularExpression("<tr[^>]*>", QRegularExpression::CaseInsensitiveOption), "\n");
    h.replace(QRegularExpression("</t[dh]>", QRegularExpression::CaseInsensitiveOption), " : ");
    h.replace(QRegularExpression("<br\\s*/?>", QRegularExpression::CaseInsensitiveOption), "\n");
    h.replace(QRegularExpression("</p>", QRegularExpression::CaseInsensitiveOption), "\n\n");
    h.replace(QRegularExpression("</li>", QRegularExpression::CaseInsensitiveOption), "\n");

    // Convertir a texto plano utilizando QTextDocument
    QTextDocument doc;
    doc.setHtml(h);
    QString texto = doc.toPlainText();

    // Normalizar saltos de línea y espacios repetitivos
    texto.replace(QRegularExpression("[ \\t]+"), " ");
    texto.replace(QRegularExpression("\\n{3,}"), "\n\n");
    texto = texto.trimmed();

    if (texto.length() > 14000) {
        texto = texto.left(14000);
    }
    return texto;
}

/**
 * @brief Calcula el solapamiento léxico de tokens de la composición respecto a las fuentes.
 */
double EnriquecedorFichasIA::calcularSolapamientoTokens(const QString &composicion, const QStringList &textosFuentes) const
{
    if (composicion.isEmpty()) return 0.0;

    QRegularExpression reTokens("[a-záéíóúüñ0-9.,/%-]+", QRegularExpression::CaseInsensitiveOption);

    // Extraer tokens significativos de la composición (longitud >= 3)
    QSet<QString> tokensComposicion;
    QRegularExpressionMatchIterator itComp = reTokens.globalMatch(composicion.toLower());
    while (itComp.hasNext()) {
        QString tok = itComp.next().captured(0);
        if (tok.length() >= 3) {
            tokensComposicion.insert(tok);
        }
    }

    if (tokensComposicion.isEmpty()) return 1.0;

    // Extraer todos los tokens de las fuentes
    QSet<QString> tokensFuentes;
    for (const QString &txt : textosFuentes) {
        QRegularExpressionMatchIterator itSrc = reTokens.globalMatch(txt.toLower());
        while (itSrc.hasNext()) {
            tokensFuentes.insert(itSrc.next().captured(0));
        }
    }

    int encontrados = 0;
    for (const QString &tok : tokensComposicion) {
        if (tokensFuentes.contains(tok)) {
            encontrados++;
        }
    }

    return static_cast<double>(encontrados) / static_cast<double>(tokensComposicion.size());
}

/**
 * @brief Determina si el artículo pertenece a cosmética, higiene o accesorios
 *        en lugar de complementos alimenticios o alimentación.
 */
bool EnriquecedorFichasIA::esCosmeticaOHigiene() const
{
    const QString texto = (m_familia + QLatin1Char(' ') + m_descripcion).toLower();
    static const QStringList kClaves = {
        QStringLiteral("cosmétic"),  QStringLiteral("cosmetic"),
        QStringLiteral("higiene"),   QStringLiteral("crema"),
        QStringLiteral("champú"),    QStringLiteral("champu"),
        QStringLiteral("jabón"),     QStringLiteral("jabon"),
        QStringLiteral("gel "),      QStringLiteral("aceite corporal"),
        QStringLiteral("sérum"),     QStringLiteral("serum"),
        QStringLiteral("labial"),    QStringLiteral("pasta dental"),
        QStringLiteral("dentífric"), QStringLiteral("dentifric"),
        QStringLiteral("desodorante"), QStringLiteral("loción"),
        QStringLiteral("locion"),    QStringLiteral("mascarilla"),
        QStringLiteral("accesorio"), QStringLiteral("difusor"),
        QStringLiteral("incienso"),  QStringLiteral("exfoliante"),
        QStringLiteral("bálsamo"),   QStringLiteral("balsamo"),
        QStringLiteral("acondicionador"), QStringLiteral("tónico"),
        QStringLiteral("tonico"),    QStringLiteral("contorno de ojos"),
        QStringLiteral("protector solar")
    };
    for (const QString &clave : kClaves) {
        if (texto.contains(clave))
            return true;
    }
    return false;
}

/**
 * @brief Genera el bloque formateado en HTML conforme a normativa UE para articulos.notas / WooCommerce.
 */
QString EnriquecedorFichasIA::formatearResultadoHtml(const ResultadoFicha &res) const
{
    auto formatearLista = [](const QString &raw) -> QString {
        QString s = raw.trimmed();
        s.replace("\r\n", "\n");
        s.replace(QRegularExpression(R"([:\s-]+\bnull\b(\s*(?:mg|g|mcg|µg|ml|%))?)", QRegularExpression::CaseInsensitiveOption), "");
        s.replace(QRegularExpression(R"(\(\s*null\s*\))", QRegularExpression::CaseInsensitiveOption), "");
        s.replace(QRegularExpression(R"(\bnull\b)", QRegularExpression::CaseInsensitiveOption), "");
        if (!s.contains("<br", Qt::CaseInsensitive) && !s.contains("<p", Qt::CaseInsensitive) && !s.contains("<li", Qt::CaseInsensitive)) {
            QStringList lineas = s.split('\n', Qt::SkipEmptyParts);
            for (QString &l : lineas) {
                l = l.trimmed();
                if (l.endsWith(':')) l.chop(1);
                l = l.trimmed();
            }
            s = lineas.join("<br>");
        }
        return s.trimmed();
    };

    const bool esCosmetica = esCosmeticaOHigiene();
    QString html;

    // 1. Descripción general (sin encabezado clínico "Indicación:")
    if (!res.descripcion.isEmpty() && res.descripcion.compare("null", Qt::CaseInsensitive) != 0) {
        QString desc = res.descripcion.trimmed();
        desc.replace("\r\n", "\n");
        if (!desc.contains("<br", Qt::CaseInsensitive) && !desc.contains("<p", Qt::CaseInsensitive)) {
            desc.replace("\n", "<br>");
        }
        html += QString("<p>%1</p>").arg(desc);
    }

    // 2. Ingredientes (un ingrediente por línea)
    if (!res.composicion.isEmpty() && res.composicion.compare("null", Qt::CaseInsensitive) != 0) {
        const QString ingHtml = formatearLista(res.composicion);
        if (!ingHtml.isEmpty()) {
            html += QString("<p><b>Ingredientes:</b><br>%1</p>").arg(ingHtml);
        }
    }

    // 3. Alérgenos (Reglamento UE 1169/2011)
    if (!res.alergenos.isEmpty() && res.alergenos.compare("null", Qt::CaseInsensitive) != 0) {
        QString aler = res.alergenos.trimmed();
        aler.replace("\r\n", "\n");
        if (!aler.contains("<br", Qt::CaseInsensitive) && !aler.contains("<p", Qt::CaseInsensitive)) {
            aler.replace("\n", "<br>");
        }
        html += QString("<p><b>Alérgenos:</b><br>%1</p>").arg(aler);
    }

    // 4. Ingredientes activos por dosis diaria (si constan cifras por dosis)
    if (!res.ingredientesActivos.isEmpty() && res.ingredientesActivos.compare("null", Qt::CaseInsensitive) != 0) {
        const QString actHtml = formatearLista(res.ingredientesActivos);
        if (!actHtml.isEmpty()) {
            html += QString("<p><b>Ingredientes activos por dosis diaria:</b><br>%1</p>").arg(actHtml);
        }
    }

    // 5. Modo de empleo / Dosis diaria recomendada
    if (!res.modoEmpleo.isEmpty() && res.modoEmpleo.compare("null", Qt::CaseInsensitive) != 0) {
        QString pos = res.modoEmpleo.trimmed();
        pos.replace("\r\n", "\n");
        if (!pos.contains("<br", Qt::CaseInsensitive) && !pos.contains("<p", Qt::CaseInsensitive)) {
            pos.replace("\n", "<br>");
        }
        const QString tituloModo =
            esCosmetica
                ? QStringLiteral("Modo de empleo:")
                : QStringLiteral("Modo de empleo / Dosis diaria recomendada:");
        html += QString("<p><b>%1</b><br>%2</p>").arg(tituloModo, pos);
    }

    // 6. Precauciones (conserva advertencias médicas de seguridad, interacciones y contraindicaciones)
    if (!res.advertencias.isEmpty() && res.advertencias.compare("null", Qt::CaseInsensitive) != 0) {
        QString prec = res.advertencias.trimmed();
        prec.replace("\r\n", "\n");
        if (!prec.contains("<br", Qt::CaseInsensitive) && !prec.contains("<p", Qt::CaseInsensitive)) {
            prec.replace("\n", "<br>");
        }
        html += QString("<p><b>Precauciones:</b><br>%1</p>").arg(prec);
    }

    // NOTA: Las fuentes consultadas se preservan en res.fuentes para la UI.
    // NOTA: No se incluye el aviso legal del RD 1487/2009 porque el tema de WordPress
    // lo inserta automáticamente según la categoría asignada en WooCommerce.
    return html;
}

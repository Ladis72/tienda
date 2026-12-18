#include "configuracionotros.h"
#include "ui_configuracionotros.h"
#include "asistenteia.h"
#include "enriquecedorfichasia.h"
#include "indexadorembeddings.h"
#include <QCoreApplication>
#include <QSettings>
#include <QFileDialog>
#include <QDir>
#include <QSqlQuery>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QUrl>
#include <QMessageBox>
#include <QTimer>

ConfiguracionOtros::ConfiguracionOtros(QWidget *parent)
    : QDialog(parent)
    , ui(new Ui::ConfiguracionOtros)
    , m_wcClient(new WooCommerceClient(this))
{
    ui->setupUi(this);
    connect(ui->pushButtonCancelar, &QPushButton::clicked, this, &QDialog::reject);
    // Leer la configuración global actual de la base de datos
    QMap<QString, QVariant> config = base.leerConfiguracion();
    ui->checkBoxRE->setChecked(config.value("recargoeq").toBool());
    
    if (ui->checkBoxNube) {
        ui->checkBoxNube->setChecked(config.value("precios_locales").toBool());
    }

    // Cargar preferencia de carga automática de stock remoto en Artículos (activada por defecto)
    if (ui->checkBoxCargarRemotoArticulos) {
        QSettings settingsArticulos(Configuracion::rutaIniLectura("Articulos/cargarRemotoDefecto"), QSettings::IniFormat);
        settingsArticulos.beginGroup("Articulos");
        ui->checkBoxCargarRemotoArticulos->setChecked(settingsArticulos.value("cargarRemotoDefecto", true).toBool());
        settingsArticulos.endGroup();
    }

    // Poblar combos de vendedores desde la base de datos
    QSqlQuery q = base.usuarios(QSqlDatabase::database(conf->getConexionLocal()));
    ui->comboBoxF1->addItem(tr("Ninguno"), QVariant());
    ui->comboBoxF2->addItem(tr("Ninguno"), QVariant());
    ui->comboBoxF3->addItem(tr("Ninguno"), QVariant());
    ui->comboBoxF4->addItem(tr("Ninguno"), QVariant());
    
    while (q.next()) {
        QString id = q.value("id").toString();
        QString nombre = q.value("nombre").toString();
        QString itemText = id + "-" + nombre;
        ui->comboBoxF1->addItem(itemText, id);
        ui->comboBoxF2->addItem(itemText, id);
        ui->comboBoxF3->addItem(itemText, id);
        ui->comboBoxF4->addItem(itemText, id);
    }

    // Cargar valores actuales de vendedores
    ui->comboBoxF1->setCurrentIndex(ui->comboBoxF1->findData(config.value("vendedor_f1").toString()));
    ui->comboBoxF2->setCurrentIndex(ui->comboBoxF2->findData(config.value("vendedor_f2").toString()));
    ui->comboBoxF3->setCurrentIndex(ui->comboBoxF3->findData(config.value("vendedor_f3").toString()));
    ui->comboBoxF4->setCurrentIndex(ui->comboBoxF4->findData(config.value("vendedor_f4").toString()));

    // Cargar configuración de Google Sheets desde tienda.ini (respetando override de usuario si /opt/tienda no fue escribible)
    QSettings settingsGS(Configuracion::rutaIniLectura("GoogleSheets/enviarGoogleSheets"), QSettings::IniFormat);
    settingsGS.beginGroup("GoogleSheets");
    ui->checkBoxGoogleSheets->setChecked(settingsGS.value("enviarGoogleSheets", false).toBool());
    ui->lineEditUrlGoogleSheets->setText(settingsGS.value("urlGoogleSheets", "").toString());
    settingsGS.endGroup();

    // Control de permisos: solo los Administradores (rol == 0) pueden modificar la configuración de IA
    bool esAdmin = (conf && conf->getRol() == 0);
    ui->comboBoxModeloOllama->setEnabled(esAdmin);
    ui->comboBoxModeloEmbedding->setEnabled(esAdmin);
    ui->lineEditUrlOllama->setEnabled(esAdmin);
    ui->pushButtonProbarOllama->setEnabled(esAdmin);
    ui->lineEditSerperKey->setEnabled(esAdmin);
    ui->lineEditTavilyKey->setEnabled(esAdmin);
    if (!esAdmin) {
        ui->lineEditSerperKey->setEchoMode(QLineEdit::Password);
        ui->lineEditTavilyKey->setEchoMode(QLineEdit::Password);
        ui->labelEstadoOllama->setText(tr("🔒 Configuración de IA reservada a Administradores"));
        ui->comboBoxModeloOllama->setToolTip(tr("Solo los administradores pueden cambiar el modelo central de IA"));
        ui->comboBoxModeloEmbedding->setToolTip(tr("Solo los administradores pueden cambiar el modelo de embeddings"));
        ui->lineEditUrlOllama->setToolTip(tr("Solo los administradores pueden cambiar la URL de Ollama"));
    }

    // Cargar configuración de Ollama: URL desde tienda.ini y modelo centralizado desde Nube / Local
    QSettings settingsOllama(Configuracion::rutaIniLectura("Ollama/url"), QSettings::IniFormat);
    settingsOllama.beginGroup("Ollama");
    ui->lineEditUrlOllama->setText(settingsOllama.value("url", "http://localhost:11434").toString());
    settingsOllama.endGroup();

    QString modeloGuardado = AsistenteIA::obtenerModeloCentralizado();
    if (!modeloGuardado.isEmpty()) {
        ui->comboBoxModeloOllama->addItem(modeloGuardado);
        ui->comboBoxModeloOllama->setCurrentText(modeloGuardado);
    }

    QString modeloEmbGuardado = IndexadorEmbeddings::obtenerModeloEmbeddings();
    if (!modeloEmbGuardado.isEmpty()) {
        ui->comboBoxModeloEmbedding->addItem(modeloEmbGuardado);
        ui->comboBoxModeloEmbedding->setCurrentText(modeloEmbGuardado);
    }

    // Cargar clave Serper API y Tavily API para búsqueda web de fichas
    ui->lineEditSerperKey->setText(EnriquecedorFichasIA::obtenerClaveSerper());
    ui->lineEditTavilyKey->setText(EnriquecedorFichasIA::obtenerClaveTavily());

    // Consultar automáticamente los modelos disponibles de Ollama en segundo plano
    QTimer::singleShot(50, this, &ConfiguracionOtros::on_pushButtonProbarOllama_clicked);

    // Inicializar fecha de sincronización de histórico a 1 de enero del año actual
    if (ui->dateEditSyncDesde) {
        ui->dateEditSyncDesde->setDate(QDate(QDate::currentDate().year(), 1, 1));
    }

    // ── Configuración de Tienda Online (WooCommerce) ──
    const WooCommerceConfig wcCfg = WooCommerceClient::cargarConfiguracion();
    ui->checkBoxActivarWooCommerce->setChecked(wcCfg.habilitado);
    ui->lineEditUrlWooCommerce->setText(wcCfg.urlTienda);
    ui->lineEditWcConsumerKey->setText(wcCfg.consumerKey);
    ui->lineEditWcConsumerSecret->setText(wcCfg.consumerSecret);
    ui->checkBoxWcAuthQuery->setChecked(wcCfg.authEnQuery);
    ui->spinBoxWcTimeout->setValue(qBound(5, wcCfg.timeoutSegundos, 120));

    // Asociar códigos internos de modo API al combo
    ui->comboBoxModoApiWooCommerce->setItemData(0, QStringLiteral("auto"));
    ui->comboBoxModoApiWooCommerce->setItemData(1, QStringLiteral("wp_json"));
    ui->comboBoxModoApiWooCommerce->setItemData(2, QStringLiteral("rest_route"));
    int idxModoWc = ui->comboBoxModoApiWooCommerce->findData(wcCfg.modoApi);
    ui->comboBoxModoApiWooCommerce->setCurrentIndex(idxModoWc >= 0 ? idxModoWc : 0);

    // Restringir la edición de credenciales de WooCommerce a Administradores (rol == 0)
    ui->checkBoxActivarWooCommerce->setEnabled(esAdmin);
    ui->lineEditUrlWooCommerce->setEnabled(esAdmin);
    ui->comboBoxModoApiWooCommerce->setEnabled(esAdmin);
    ui->lineEditWcConsumerKey->setEnabled(esAdmin);
    ui->lineEditWcConsumerSecret->setEnabled(esAdmin);
    ui->checkBoxWcAuthQuery->setEnabled(esAdmin);
    ui->spinBoxWcTimeout->setEnabled(esAdmin);
    ui->pushButtonProbarWooCommerce->setEnabled(esAdmin);
    if (!esAdmin) {
        ui->lineEditWcConsumerKey->setEchoMode(QLineEdit::Password);
        ui->lineEditWcConsumerSecret->setEchoMode(QLineEdit::Password);
        ui->labelEstadoWooCommerce->setText(tr("🔒 Configuración de WooCommerce reservada a Administradores"));
    }
}

void ConfiguracionOtros::seleccionarPestanaWooCommerce()
{
    if (ui && ui->tabWidget && ui->tabWooCommerce) {
        ui->tabWidget->setCurrentWidget(ui->tabWooCommerce);
    }
}

WooCommerceConfig ConfiguracionOtros::recogerConfigWooCommerce() const
{
    WooCommerceConfig cfg;
    cfg.habilitado = ui->checkBoxActivarWooCommerce->isChecked();
    cfg.urlTienda = ui->lineEditUrlWooCommerce->text().trimmed();
    cfg.consumerKey = ui->lineEditWcConsumerKey->text().trimmed();
    cfg.consumerSecret = ui->lineEditWcConsumerSecret->text().trimmed();
    const QString modo = ui->comboBoxModoApiWooCommerce->currentData().toString().trimmed();
    cfg.modoApi = modo.isEmpty() ? QStringLiteral("auto") : modo;
    cfg.authEnQuery = ui->checkBoxWcAuthQuery->isChecked();
    cfg.timeoutSegundos = ui->spinBoxWcTimeout->value();
    return cfg;
}

ConfiguracionOtros::~ConfiguracionOtros()
{
    delete ui;
}

void ConfiguracionOtros::on_pushButtonAceptar_clicked()
{
    QMap<QString, QVariant> config;
    config["recargoeq"] = ui->checkBoxRE->isChecked() ? 1 : 0;
    
    if (ui->checkBoxNube) {
        config["precios_locales"] = ui->checkBoxNube->isChecked() ? 1 : 0;
    }

    config["vendedor_f1"] = ui->comboBoxF1->currentData();
    config["vendedor_f2"] = ui->comboBoxF2->currentData();
    config["vendedor_f3"] = ui->comboBoxF3->currentData();
    config["vendedor_f4"] = ui->comboBoxF4->currentData();
    
    // Guardar la configuración actualizada en la base de datos
    base.GuardarConfiguracion(config);
    conf->setUsarPreciosLocales(ui->checkBoxNube->isChecked());

    // Guardar configuración de Google Sheets y Ollama en tienda.ini (con fallback a usuario si global no es escribible)
    QString iniPath = Configuracion::rutaIniEscritura();
    QSettings settings(iniPath, QSettings::IniFormat);
    settings.beginGroup("Articulos");
    settings.setValue("cargarRemotoDefecto",
                      ui->checkBoxCargarRemotoArticulos && ui->checkBoxCargarRemotoArticulos->isChecked());
    settings.endGroup();

    settings.beginGroup("GoogleSheets");
    settings.setValue("enviarGoogleSheets", ui->checkBoxGoogleSheets->isChecked());
    settings.setValue("urlGoogleSheets", ui->lineEditUrlGoogleSheets->text().trimmed());
    settings.endGroup();

    // Guardar configuración de Ollama (exclusivo para Administradores con Rol 0)
    bool esAdmin = (conf && conf->getRol() == 0);
    if (esAdmin) {
        settings.beginGroup("Ollama");
        QString urlOllama = ui->lineEditUrlOllama->text().trimmed();
        settings.setValue("url", urlOllama);
        settings.endGroup();

        // Guardar clave Serper API y Tavily API
        EnriquecedorFichasIA::guardarClaveSerper(ui->lineEditSerperKey->text().trimmed());
        EnriquecedorFichasIA::guardarClaveTavily(ui->lineEditTavilyKey->text().trimmed());

        QString modeloAnterior = AsistenteIA::obtenerModeloCentralizado();
        QString nuevoModelo = ui->comboBoxModeloOllama->currentText().trimmed();

        // Guardar modelo en base de datos centralizada (Nube / Local / tienda.ini)
        AsistenteIA::guardarModeloCentralizado(nuevoModelo);

        // Guardar modelo de embeddings centralizado (Nube / Local / tienda.ini)
        QString embAnterior = IndexadorEmbeddings::obtenerModeloEmbeddings();
        QString nuevoEmb = ui->comboBoxModeloEmbedding->currentText().trimmed();
        if (!nuevoEmb.isEmpty()) {
            IndexadorEmbeddings::guardarModeloEmbeddings(nuevoEmb);
            if (!embAnterior.isEmpty() && embAnterior != nuevoEmb) {
                QMessageBox::information(
                    this,
                    tr("Modelo de Embeddings Actualizado"),
                    tr("Se ha cambiado el modelo de embeddings de '%1' a '%2'.\n\n"
                       "Recuerda abrir 'Conocimiento IA' y pulsar 'Regenerar Índice Semántico' "
                       "para recalcular los vectores con el nuevo modelo.")
                        .arg(embAnterior, nuevoEmb));
            }
        }

        // Guardar configuración de WooCommerce (exclusivo para Administradores)
        WooCommerceClient::guardarConfiguracion(recogerConfigWooCommerce());

        // Si el modelo ha cambiado, descargar el modelo anterior de la memoria VRAM
        if (!modeloAnterior.isEmpty() && modeloAnterior != nuevoModelo) {
            if (urlOllama.isEmpty()) urlOllama = "http://localhost:11434";
            if (urlOllama.endsWith("/")) urlOllama.chop(1);

            QNetworkAccessManager *mgr = new QNetworkAccessManager(this);
            QNetworkRequest req((QUrl(urlOllama + "/api/generate")));
            req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
            QJsonObject obj;
            obj["model"] = modeloAnterior;
            obj["keep_alive"] = 0;
            QNetworkReply *reply = mgr->post(req, QJsonDocument(obj).toJson(QJsonDocument::Compact));
            connect(reply, &QNetworkReply::finished, [reply, mgr]() {
                reply->deleteLater();
                mgr->deleteLater();
            });
        }
    }

    emit accept();
}

void ConfiguracionOtros::on_pushButtonProbarOllama_clicked()
{
    QString urlStr = ui->lineEditUrlOllama->text().trimmed();
    if (urlStr.isEmpty()) urlStr = "http://localhost:11434";
    if (urlStr.endsWith("/")) urlStr.chop(1);

    ui->labelEstadoOllama->setText("Comprobando conexión con " + urlStr + "...");
    ui->pushButtonProbarOllama->setEnabled(false);

    QNetworkAccessManager *mgr = new QNetworkAccessManager(this);
    QUrl url(urlStr + "/api/tags");
    QNetworkRequest req(url);

    QNetworkReply *reply = mgr->get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply, mgr]() {
        reply->deleteLater();
        mgr->deleteLater();
        bool esAdmin = (conf && conf->getRol() == 0);
        ui->pushButtonProbarOllama->setEnabled(esAdmin);

        if (reply->error() != QNetworkReply::NoError) {
            ui->labelEstadoOllama->setText("❌ Error conectando: " + reply->errorString());
            return;
        }

        QByteArray data = reply->readAll();
        QJsonDocument doc = QJsonDocument::fromJson(data);
        if (!doc.isObject()) {
            ui->labelEstadoOllama->setText("❌ Respuesta no válida del servidor Ollama.");
            return;
        }

        QJsonArray modelsArray = doc.object().value("models").toArray();
        QStringList modelos;
        for (const QJsonValue &v : modelsArray) {
            QString name = v.toObject().value("name").toString();
            if (!name.isEmpty()) modelos.append(name);
        }

        if (modelos.isEmpty()) {
            ui->labelEstadoOllama->setText("⚠️ Conectado a Ollama, pero no hay modelos descargados.");
            return;
        }

        QStringList modelosChat;
        QStringList modelosEmbed;
        for (const QString &m : modelos) {
            if (IndexadorEmbeddings::esModeloEmbedding(m)) {
                modelosEmbed.append(m);
            } else {
                modelosChat.append(m);
            }
        }

        // Rellenar combo de modelo de chat (fallback a todos si no hubiera modelos no-embedding)
        QString actual = ui->comboBoxModeloOllama->currentText().trimmed();
        ui->comboBoxModeloOllama->clear();
        const QStringList &listaChat = modelosChat.isEmpty() ? modelos : modelosChat;
        for (const QString &m : listaChat) {
            ui->comboBoxModeloOllama->addItem(m);
        }

        int idx = ui->comboBoxModeloOllama->findText(actual);
        if (idx >= 0) {
            ui->comboBoxModeloOllama->setCurrentIndex(idx);
        } else if (!actual.isEmpty()) {
            ui->comboBoxModeloOllama->setCurrentText(actual);
        } else {
            ui->comboBoxModeloOllama->setCurrentIndex(0);
        }

        // Rellenar combo de modelo de embeddings (priorizando modelos dedicados a embeddings)
        QString actualEmb = ui->comboBoxModeloEmbedding->currentText().trimmed();
        ui->comboBoxModeloEmbedding->clear();
        for (const QString &m : modelosEmbed) {
            ui->comboBoxModeloEmbedding->addItem(m);
        }
        for (const QString &m : modelosChat) {
            ui->comboBoxModeloEmbedding->addItem(m);
        }

        if (!actualEmb.isEmpty()) {
            int idxEmb = ui->comboBoxModeloEmbedding->findText(actualEmb);
            if (idxEmb >= 0) {
                ui->comboBoxModeloEmbedding->setCurrentIndex(idxEmb);
            } else {
                ui->comboBoxModeloEmbedding->insertItem(0, actualEmb);
                ui->comboBoxModeloEmbedding->setCurrentIndex(0);
            }
        } else if (ui->comboBoxModeloEmbedding->count() > 0) {
            ui->comboBoxModeloEmbedding->setCurrentIndex(0);
        }

        ui->labelEstadoOllama->setText(QString("✅ Conexión exitosa. %1 modelo(s) detectado(s) (%2 de embeddings).")
                                           .arg(modelos.size()).arg(modelosEmbed.size()));
    });
}

/**
 * @brief Vuelca el histórico de tickets, arqueos y stock local a la nube (nubeCervantes).
 */
void ConfiguracionOtros::on_pushButtonSincronizarNube_clicked()
{
    ui->pushButtonSincronizarNube->setEnabled(false);
    ui->labelEstadoSyncNube->setText("Sincronizando histórico con la nube... Por favor, espera.");
    qApp->processEvents();

    int idTienda = conf ? conf->getIdTienda() : 1;
    QString fechaDesde = ui->dateEditSyncDesde->date().toString("yyyy-MM-dd");

    QString resultado;
    bool ok = baseDatos::volcarHistoricoLocalANube(idTienda, fechaDesde, resultado);

    ui->pushButtonSincronizarNube->setEnabled(true);
    if (ok) {
        ui->labelEstadoSyncNube->setText("✅ " + resultado.replace("\n", " "));
        QMessageBox::information(this, "Sincronización Nube", resultado);
    } else {
        ui->labelEstadoSyncNube->setText("❌ Error: " + resultado);
        QMessageBox::warning(this, "Error de Sincronización", resultado);
    }
}

/**
 * @brief Prueba la conexión contra WooCommerce usando los valores actuales del formulario.
 */
void ConfiguracionOtros::on_pushButtonProbarWooCommerce_clicked()
{
    const WooCommerceConfig cfg = recogerConfigWooCommerce();
    if (!cfg.tieneCredenciales()) {
        ui->labelEstadoWooCommerce->setText(
            tr("⚠️ Introduce la URL, la Consumer Key y la Consumer Secret antes de probar."));
        return;
    }

    ui->pushButtonProbarWooCommerce->setEnabled(false);
    ui->labelEstadoWooCommerce->setText(
        tr("Comprobando conexión con %1...").arg(cfg.urlTienda));

    m_wcClient->setConfiguracion(cfg);
    m_wcClient->probarConexion([this](const WooCommerceRespuesta &resp) {
        const bool esAdmin = (conf && conf->getRol() == 0);
        ui->pushButtonProbarWooCommerce->setEnabled(esAdmin);

        if (resp.ok) {
            QString detalle = tr("✅ Conexión correcta mediante %1").arg(resp.rutaApiUsada);
            if (resp.totalItems >= 0) {
                detalle += tr(" (%1 producto(s) en la web)").arg(resp.totalItems);
            }
            detalle += QLatin1Char('.');
            ui->labelEstadoWooCommerce->setText(detalle);
        } else {
            ui->labelEstadoWooCommerce->setText(tr("❌ Error: %1").arg(resp.error));
        }
    });
}


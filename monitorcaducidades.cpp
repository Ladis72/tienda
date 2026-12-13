#include "monitorcaducidades.h"
#include "configuracion.h"
#include <QSettings>
#include <QSqlRecord>
#include <QUuid>
#include <QTcpSocket>

MonitorCaducidades::MonitorCaducidades(QString conexionLocal, QObject *parent)
    : QObject(parent)
{
    // Obtener parámetros de conexión en el hilo principal para usarlos luego en el hilo secundario
    QSqlDatabase baseOriginal = QSqlDatabase::database(conexionLocal);
    m_driver = baseOriginal.driverName();
    m_host = baseOriginal.hostName();
    m_port = baseOriginal.port();
    m_dbName = baseOriginal.databaseName();
    m_user = baseOriginal.userName();
    m_password = baseOriginal.password();
}

MonitorCaducidades::~MonitorCaducidades()
{
}

void MonitorCaducidades::iniciar()
{
    // Función de inicialización simplificada (ahora se lanza ejecutarAnalisis directamente)
    ejecutarAnalisis();
}

void MonitorCaducidades::ejecutarAnalisis()
{
    qDebug() << "MonitorCaducidades: Ejecutando análisis inteligente en hilo secundario...";
    QList<RecomendacionCaducidad> listaRecomendaciones;
    QDate hoy = QDate::currentDate();
    
    // Clonar conexión base de datos para usar en este hilo sin colisionar con TPV principal ni otros hilos muertos
    QString connectionName = "Monitor_Local_" + QUuid::createUuid().toString(QUuid::WithoutBraces);
    QSqlDatabase dbLocal = QSqlDatabase::addDatabase(m_driver, connectionName);
    dbLocal.setHostName(m_host);
    if (m_port > 0) dbLocal.setPort(m_port);
    dbLocal.setDatabaseName(m_dbName);
    dbLocal.setUserName(m_user);
    dbLocal.setPassword(m_password);

    if (!dbLocal.open()) {
        dbLocal = QSqlDatabase();
        QSqlDatabase::removeDatabase(connectionName);
        emit errorOcurrido("MonitorCaducidades: No se pudo abrir la BD local.");
        emit finished();
        return;
    }

    // Usar un cerrojo (lock) a nivel de base de datos para evitar que múltiples 
    // instancias de la aplicación ejecuten este hilo a la vez. 
    // Si la app crashea, MariaDB libera el lock automáticamente al perder la conexión.
    QSqlQuery qLock(dbLocal);
    qLock.exec("SELECT GET_LOCK('monitor_caducidades_lock', 0)");
    if (qLock.next() && qLock.value(0).toInt() != 1) {
        dbLocal.close();
        dbLocal = QSqlDatabase();
        QSqlDatabase::removeDatabase(connectionName);
        emit errorOcurrido("El análisis de caducidades ya se está ejecutando en otra instancia o en otra máquina en este momento. Por favor, inténtelo de nuevo más tarde.");
        emit finished();
        return;
    }
    // Obtener id de la tienda local
    int idTiendaLocal = 1;
    QSqlQuery qIdTienda(dbLocal);
    if (qIdTienda.exec("SELECT id FROM tiendas WHERE local = 1 LIMIT 1") && qIdTienda.next()) {
        idTiendaLocal = qIdTienda.value(0).toInt();
    }

    // 1. PRIORIZAR NUBE: Si está configurada y accesible, consultar stock y ventas consolidados en la nube
    bool usarNube = false;
    QString connNube = "Monitor_Nube_" + QUuid::createUuid().toString(QUuid::WithoutBraces);
    QMap<int, QString> nombresTiendasNube;
    QSqlQuery qConfNube(dbLocal);
    if (qConfNube.exec("SELECT servidor, puerto, baseDatos, usuario, clave, ssl_ca FROM config_nube WHERE id = 1") && qConfNube.next()) {
        QString host = qConfNube.value(0).toString().trimmed();
        int port = qConfNube.value(1).toInt() > 0 ? qConfNube.value(1).toInt() : 3306;
        
        QTcpSocket sockTest;
        sockTest.connectToHost(host, port);
        bool sockOk = sockTest.waitForConnected(1500);
        if (!sockOk) {
            // Abortar explícitamente el socket antes de reintentar con el host de respaldo
            sockTest.abort();
            QSettings s(Configuracion::rutaIniLectura("Nube/host"), QSettings::IniFormat);
            QString hostFallback = s.value("Nube/host", "").toString().trimmed();
            if (!hostFallback.isEmpty() && hostFallback != host) {
                sockTest.connectToHost(hostFallback, port);
                if (sockTest.waitForConnected(1500)) {
                    host = hostFallback;
                    sockOk = true;
                }
            }
        }
        sockTest.disconnectFromHost();
        
        if (sockOk) {
            QSqlDatabase dbNube = QSqlDatabase::addDatabase("QMYSQL", connNube);
            dbNube.setHostName(host);
            dbNube.setPort(port);
            dbNube.setDatabaseName(qConfNube.value(2).toString());
            dbNube.setUserName(qConfNube.value(3).toString());
            dbNube.setPassword(qConfNube.value(4).toString());
            dbNube.setConnectOptions("MYSQL_OPT_CONNECT_TIMEOUT=2;MYSQL_OPT_READ_TIMEOUT=5");
            if (dbNube.open()) {
                usarNube = true;
                qDebug() << "MonitorCaducidades: Conectado a la Nube para análisis consolidado rápido.";
                QSqlQuery qTN(dbNube);
                if (qTN.exec("SELECT id, nombre FROM tiendas WHERE id != " + QString::number(idTiendaLocal))) {
                    while (qTN.next()) {
                        nombresTiendasNube[qTN.value(0).toInt()] = qTN.value(1).toString();
                    }
                }
            } else {
                dbNube = QSqlDatabase();
                QSqlDatabase::removeDatabase(connNube);
            }
        }
    }

    // 2. FALLBACK: Solo pre-conectar a tiendas remotas individuales si la Nube NO está disponible
    QList<QString> conexionesRemotasActivas;
    QMap<QString, QString> nombresTiendasRemotas;
    if (!usarNube) {
        qDebug() << "MonitorCaducidades: Nube no disponible. Pre-conectando a tiendas remotas individuales...";
        QSqlQuery qTiendas(dbLocal);
        qTiendas.exec("SELECT id, nombre, baseDatos, usuario, password, ip, puerto FROM tiendas WHERE local = 0");
        while (qTiendas.next()) {
            QString connRemote = "Monitor_Remote_" + qTiendas.value("id").toString() + "_" + QUuid::createUuid().toString(QUuid::WithoutBraces);
            QSqlDatabase dbRemote = QSqlDatabase::addDatabase("QMYSQL", connRemote);
            dbRemote.setHostName(qTiendas.value("ip").toString());
            dbRemote.setPort(qTiendas.value("puerto").toInt());
            dbRemote.setDatabaseName(qTiendas.value("baseDatos").toString());
            dbRemote.setUserName(qTiendas.value("usuario").toString());
            dbRemote.setPassword(qTiendas.value("password").toString());
            dbRemote.setConnectOptions("MYSQL_OPT_CONNECT_TIMEOUT=2"); 
            
            if (dbRemote.open()) {
                conexionesRemotasActivas.append(connRemote);
                nombresTiendasRemotas[connRemote] = qTiendas.value("nombre").toString();
            } else {
                dbRemote = QSqlDatabase();
                QSqlDatabase::removeDatabase(connRemote);
            }
        }
    }

    // Buscar lotes próximos a caducar (en menos de 1 año) con stock > 0,
    // excluyendo el lote comodín '2000-01-01'.
    QSqlQuery qLotes(dbLocal);
    qLotes.prepare("SELECT ean, lote, DATE_FORMAT(fecha, '%Y-%m-%d') as fecha_str, cantidad FROM lotes "
                   "WHERE fecha <= DATE_ADD(CURDATE(), INTERVAL 1 YEAR) "
                   "AND fecha != '2000-01-01' AND cantidad > 0");
    if (!qLotes.exec()) {
        const QString errTxt = qLotes.lastError().text();
        qDebug() << "MonitorCaducidades Error SQL:" << errTxt;
        qLock.exec("SELECT RELEASE_LOCK('monitor_caducidades_lock')");
        qLock.finish();
        qIdTienda.finish();
        qLotes.finish();
        dbLocal.close();
        dbLocal = QSqlDatabase();
        if (usarNube && QSqlDatabase::contains(connNube)) {
            QSqlDatabase::database(connNube).close();
            QSqlDatabase::removeDatabase(connNube);
        }
        for (const QString &connRemote : conexionesRemotasActivas) {
            if (QSqlDatabase::contains(connRemote)) {
                QSqlDatabase::database(connRemote).close();
                QSqlDatabase::removeDatabase(connRemote);
            }
        }
        if (QSqlDatabase::contains(connectionName)) {
            QSqlDatabase::removeDatabase(connectionName);
        }
        emit errorOcurrido("MonitorCaducidades: Error consultando lotes: " + errTxt);
        emit finished();
        return;
    }

    // Ya están declaradas arriba: listaRecomendaciones y QDate hoy = QDate::currentDate();

    while (qLotes.next()) {
        RecomendacionCaducidad rec;
        rec.ean = qLotes.value("ean").toString();
        rec.lote = qLotes.value("lote").toString();
        rec.fechaCaducidad = QDate::fromString(qLotes.value("fecha_str").toString(), "yyyy-MM-dd");
        rec.stockLote = qLotes.value("cantidad").toDouble();
        
        rec.diasRestantes = hoy.daysTo(rec.fechaCaducidad);
        
        // Ignorar fechas inválidas o lotes que caducan en más de 1 año, 
        // incluso si las ventas son 0 o la BD los ha filtrado mal.
        if (!rec.fechaCaducidad.isValid() || rec.diasRestantes > 365) {
            continue;
        }
        
        if (rec.diasRestantes <= 180) {
            rec.nivelAlerta = 2; // Crítico (6 meses)
        } else {
            rec.nivelAlerta = 1; // Aviso (1 año)
        }

        // Obtener descripción
        QSqlQuery qArt(dbLocal);
        qArt.prepare("SELECT descripcion FROM articulos WHERE cod = ?");
        qArt.bindValue(0, rec.ean);
        if (qArt.exec() && qArt.first()) {
            rec.descripcion = qArt.value(0).toString();
        } else {
            rec.descripcion = "Articulo Desconocido";
        }

        // Calcular velocidad de venta del ÚLTIMO AÑO
        QSqlQuery qVentas(dbLocal);
        qVentas.prepare("SELECT SUM(cantidad) FROM lineasticket "
                        "WHERE cod = ? AND fecha >= DATE_SUB(CURDATE(), INTERVAL 1 YEAR)");
        qVentas.bindValue(0, rec.ean);
        int ventasAnuales = 0;
        if (qVentas.exec() && qVentas.first()) {
            ventasAnuales = qVentas.value(0).toInt();
        }
        
        rec.mediaVentaMensualLocal = ventasAnuales / 12.0;
        
        // Restar un margen de consumo para el cliente (ej. 30 días)
        int diasUtiles = rec.diasRestantes - 30;
        if (diasUtiles < 0) diasUtiles = 0;
        
        // Venta estimada local durante los días útiles
        double ventaPrevistaLocal = (ventasAnuales / 365.0) * diasUtiles;
        double excedenteLocal = rec.stockLote - ventaPrevistaLocal;
        
        // Si hay excedente (no da tiempo a venderlo localmente con margen)
        if (excedenteLocal > 0) {
            double mejorCapacidadAbsorcion = 0;
            QString mejorTienda = "";
            double ventasMesMejorTienda = 0;

            if (usarNube) {
                QSqlDatabase dbNube = QSqlDatabase::database(connNube);

                // 1. Obtener ventas anuales de todas las tiendas remotas en una sola consulta
                QMap<int, int> ventasPorTienda;
                QSqlQuery qVN(dbNube);
                qVN.prepare("SELECT id_tienda, COALESCE(SUM(cantidad), 0) FROM lineasticket_nube "
                            "WHERE cod = :cod AND fecha >= DATE_SUB(CURDATE(), INTERVAL 1 YEAR) AND id_tienda != :idLocal "
                            "GROUP BY id_tienda");
                qVN.bindValue(":cod", rec.ean);
                qVN.bindValue(":idLocal", idTiendaLocal);
                if (qVN.exec()) {
                    while (qVN.next()) {
                        ventasPorTienda[qVN.value(0).toInt()] = qVN.value(1).toInt();
                    }
                }

                // 2. Obtener stock actual de tiendas remotas en una sola consulta
                QMap<int, double> stockPorTienda;
                QSqlQuery qSN(dbNube);
                qSN.prepare("SELECT id_tienda, COALESCE(SUM(cantidad), 0) FROM stock_tiendas_nube "
                            "WHERE cod = :cod AND cantidad > 0 AND fecha >= CURDATE() AND id_tienda != :idLocal "
                            "GROUP BY id_tienda");
                qSN.bindValue(":cod", rec.ean);
                qSN.bindValue(":idLocal", idTiendaLocal);
                if (qSN.exec()) {
                    while (qSN.next()) {
                        stockPorTienda[qSN.value(0).toInt()] = qSN.value(1).toDouble();
                    }
                }

                // 3. Evaluar capacidad de absorción para cada tienda remota
                for (auto it = nombresTiendasNube.begin(); it != nombresTiendasNube.end(); ++it) {
                    int idTienda = it.key();
                    QString nombreT = it.value();
                    int ventasAnualesR = ventasPorTienda.value(idTienda, 0);
                    double ventasDiariasR = ventasAnualesR / 365.0;
                    if (ventasDiariasR <= 0) continue;

                    double stockRemoto = stockPorTienda.value(idTienda, 0.0);
                    double diasAgotarPropio = stockRemoto / ventasDiariasR;
                    double diasSobrantes = diasUtiles - diasAgotarPropio;

                    if (diasSobrantes > 0) {
                        double capacidadAbsorcion = diasSobrantes * ventasDiariasR;
                        if (capacidadAbsorcion > mejorCapacidadAbsorcion) {
                            mejorCapacidadAbsorcion = capacidadAbsorcion;
                            mejorTienda = nombreT;
                            ventasMesMejorTienda = ventasAnualesR / 12.0;
                        }
                    }
                }
            } else {
                // Fallback: Usar las conexiones remotas precargadas
                for (const QString &connRemote : conexionesRemotasActivas) {
                    QSqlDatabase dbRemote = QSqlDatabase::database(connRemote);
                    
                    // 1. Obtener ventas anuales de esta tienda remota
                    QSqlQuery qVentasR(dbRemote);
                    qVentasR.prepare("SELECT SUM(cantidad) FROM lineasticket WHERE cod = ? AND fecha >= DATE_SUB(CURDATE(), INTERVAL 1 YEAR)");
                    qVentasR.bindValue(0, rec.ean);
                    int ventasAnualesR = 0;
                    if (qVentasR.exec() && qVentasR.first()) {
                        ventasAnualesR = qVentasR.value(0).toInt();
                    }
                    
                    double ventasDiariasR = ventasAnualesR / 365.0;
                    
                    // Si la tienda apenas vende este producto, ignorar
                    if (ventasDiariasR <= 0) continue;
                    
                    // 2. Obtener el stock actual remanente de la tienda remota para este EAN
                    QSqlQuery qStockR(dbRemote);
                    qStockR.prepare("SELECT SUM(cantidad) FROM lotes WHERE ean = ? AND cantidad > 0 AND fecha >= CURDATE()");
                    qStockR.bindValue(0, rec.ean);
                    double stockRemoto = 0;
                    if (qStockR.exec() && qStockR.first()) {
                        stockRemoto = qStockR.value(0).toDouble();
                    }
                    
                    // 3. Capacidad de Absorción
                    // Días que la tienda remota tardará en liquidar su stock actual
                    double diasAgotarPropio = stockRemoto / ventasDiariasR;
                    
                    // Días sobrantes desde que agotan su stock hasta nuestra fecha de caducidad útil
                    double diasSobrantes = diasUtiles - diasAgotarPropio;
                    
                    if (diasSobrantes > 0) {
                        // Tienen un hueco de X días donde no tienen stock y pueden vender el nuestro
                        double capacidadAbsorcion = diasSobrantes * ventasDiariasR;
                        
                        if (capacidadAbsorcion > mejorCapacidadAbsorcion) {
                            mejorCapacidadAbsorcion = capacidadAbsorcion;
                            mejorTienda = nombresTiendasRemotas[connRemote];
                            ventasMesMejorTienda = ventasAnualesR / 12.0;
                        }
                    }
                } // fin búsqueda tiendas remotas
            }

            if (!mejorTienda.isEmpty()) {
                int cantidadMandar = qMin((int)qRound(excedenteLocal), (int)qRound(mejorCapacidadAbsorcion));
                if (cantidadMandar > 0) {
                    rec.sugerencia = QString("Traspasar %1 uds a %2 (Venden %3/mes y tienen déficit de stock)").arg(cantidadMandar).arg(mejorTienda).arg(ventasMesMejorTienda, 0, 'f', 1);
                } else {
                    rec.sugerencia = QString("Riesgo inminente. Sugerencia: Aplicar promoción. (Sobran: %1 uds)").arg(qRound(excedenteLocal));
                }
            } else {
                rec.sugerencia = QString("Riesgo inminente. Sugerencia: Aplicar promoción. (Sobran: %1 uds)").arg(qRound(excedenteLocal));
            }
            
            listaRecomendaciones.append(rec);
        }
    }
    
    // Liberar cerrojo distribuido de base de datos
    qLock.exec("SELECT RELEASE_LOCK('monitor_caducidades_lock')");
    qLock.finish();
    qIdTienda.finish();
    qLotes.finish();
    dbLocal.close();
    dbLocal = QSqlDatabase();

    // Limpiar y desregistrar las conexiones temporales del pool global de Qt
    if (usarNube && QSqlDatabase::contains(connNube)) {
        QSqlDatabase::database(connNube).close();
        QSqlDatabase::removeDatabase(connNube);
    }
    for (const QString &connRemote : conexionesRemotasActivas) {
        if (QSqlDatabase::contains(connRemote)) {
            QSqlDatabase::database(connRemote).close();
            QSqlDatabase::removeDatabase(connRemote);
        }
    }
    if (QSqlDatabase::contains(connectionName)) {
        QSqlDatabase::removeDatabase(connectionName);
    }
    
    // Notificamos a la UI si hay recomendaciones (o lista vacía)
    emit analisisCompletado(listaRecomendaciones);
    emit finished();
}

#ifndef CONEXION_H
#define CONEXION_H

#include "configuracion.h"
#include <QCoreApplication>
#include <QMessageBox>
#include <QSettings>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>

/*
    SEC-01: Funciones de ayuda para abrir conexiones a la base de datos.
    Las credenciales se leen del fichero tienda.ini (excluido de Git).
*/

//! [0]
/**
 * @brief Crea la conexión por defecto leyendo credenciales de tienda.ini.
 *
 * Prioriza el fichero del usuario (~/.config/Ladis/tienda.ini) si tiene una conexión propia;
 * en caso contrario utiliza el fichero global compartido (/opt/tienda/tienda.ini).
 * @code
 *   [BaseDatos]
 *   host=localhost
 *   puerto=3306
 *   baseDatos=tiendaNueva
 *   usuario=root
 *   clave=miContraseña
 * @endcode
 *
 * @return true si la conexión se abre correctamente.
 */
[[maybe_unused]] static bool createConnection()
{
    // SEC-01: Leer credenciales desde el archivo de conexión activo (por usuario o global)
    QString iniPath = Configuracion::rutaIniConexion();
    QSettings settings(iniPath, QSettings::IniFormat);
    settings.beginGroup("BaseDatos");

    QString host     = settings.value("host", "localhost").toString();
    int     puerto   = settings.value("puerto", 3306).toInt();
    QString baseDatos= settings.value("baseDatos", "tiendaNueva").toString();
    QString usuario  = settings.value("usuario", "").toString();
    QString clave    = settings.value("clave", "").toString();
    settings.endGroup();

    if (usuario.isEmpty()) {
        QMessageBox::critical(nullptr, "Error de configuración",
            "No se ha encontrado el fichero de configuración tienda.ini\n"
            "o falta el campo 'usuario' en la sección [BaseDatos].\n\n"
            "Ruta esperada: " + iniPath);
        return false;
    }

    QSqlDatabase db = QSqlDatabase::contains("DB")
                          ? QSqlDatabase::database("DB")
                          : QSqlDatabase::addDatabase("QMYSQL", "DB");
    if (db.isOpen()) {
        db.close();
    }
    db.setConnectOptions(
        "MYSQL_OPT_CONNECT_TIMEOUT=3;MYSQL_OPT_READ_TIMEOUT=10;MYSQL_OPT_WRITE_TIMEOUT=10");
    db.setHostName(host);
    db.setDatabaseName(baseDatos);
    db.setUserName(usuario);
    db.setPassword(clave);
    db.setPort(puerto);
    if (!db.open()) {
        QMessageBox mensaje;
        mensaje.setText("No se puede continuar" + db.lastError().text());
        mensaje.setWindowTitle("Error");
        mensaje.exec();
        return false;
    }

    // Comprobar si la base de datos está vacía o incompleta (si falta la tabla 'usuarios')
    QSqlQuery checkEmpty(db);
    checkEmpty.exec("SELECT COUNT(*) FROM information_schema.tables WHERE table_schema = DATABASE() AND table_name = 'usuarios'");
    if (checkEmpty.next() && checkEmpty.value(0).toInt() == 0) {
        db.close();
        return false; // Tratar como conexión fallida para abrir el asistente de instalación
    }

    // Asegurar de forma eficiente que las columnas de notas existen en albaranes_tmp y pedidos
    QSqlQuery checkQuery(db);
    
    // Comprobar si existe la columna en 'albaranes_tmp'
    checkQuery.prepare("SELECT COUNT(*) FROM information_schema.columns "
                       "WHERE table_schema = DATABASE() AND table_name = 'albaranes_tmp' AND column_name = 'notas'");
    if (checkQuery.exec() && checkQuery.next() && checkQuery.value(0).toInt() == 0) {
        QSqlQuery queryAlter(db);
        queryAlter.exec("ALTER TABLE albaranes_tmp ADD COLUMN notas TEXT NULL");
    }

    // Comprobar si existe la columna en 'pedidos'
    checkQuery.prepare("SELECT COUNT(*) FROM information_schema.columns "
                       "WHERE table_schema = DATABASE() AND table_name = 'pedidos' AND column_name = 'notas'");
    if (checkQuery.exec() && checkQuery.next() && checkQuery.value(0).toInt() == 0) {
        QSqlQuery queryAlter(db);
        queryAlter.exec("ALTER TABLE pedidos ADD COLUMN notas TEXT NULL");
    }

    // Comprobar si existe la columna en 'facturas'
    checkQuery.prepare("SELECT COUNT(*) FROM information_schema.columns "
                       "WHERE table_schema = DATABASE() AND table_name = 'facturas' AND column_name = 'notas'");
    if (checkQuery.exec() && checkQuery.next() && checkQuery.value(0).toInt() == 0) {
        QSqlQuery queryAlter(db);
        queryAlter.exec("ALTER TABLE facturas ADD COLUMN notas TEXT NULL");
    }

    // Comprobar si existe la columna en 'albaranes'
    checkQuery.prepare("SELECT COUNT(*) FROM information_schema.columns "
                       "WHERE table_schema = DATABASE() AND table_name = 'albaranes' AND column_name = 'notas'");
    if (checkQuery.exec() && checkQuery.next() && checkQuery.value(0).toInt() == 0) {
        QSqlQuery queryAlter(db);
        queryAlter.exec("ALTER TABLE albaranes ADD COLUMN notas TEXT NULL");
    }

    return true;
}
#include <QDebug>
#include <QTcpSocket>

/**
 * @brief Crea una conexión remota a una base de datos MySQL de otra tienda.
 * Realiza un pre-chequeo TCP rápido (600ms) para evitar congelaciones de la UI
 * en tiendas apagadas o desconectadas, y no muestra QMessageBox bloqueantes si falla.
 */
[[maybe_unused]] static bool createConnection(QString host,
                             QString puerto,
                             QString baseDatos,
                             QString usuario,
                             QString clave,
                             QString nombreConexion,
                             QString sslCa = QString())
{
    int portInt = puerto.toInt();
    if (portInt <= 0) {
        portInt = 3306;
    }

    // Comprobación rápida por socket TCP (timeout 1500ms).
    // Si la máquina está apagada o fuera de red, abortamos inmediatamente sin esperar
    // los timeouts del driver MySQL ni congelar la interfaz.
    QTcpSocket sockTest;
    sockTest.connectToHost(host, portInt);
    bool socketOk = sockTest.waitForConnected(1500);

    // Fallback dinámico: si el host indicado (ej. un dominio DDNS) falla, consultar la IP
    // registrada para esa tienda en la tabla 'tiendas' local sin usar IPs hardcodeadas en C++.
    if (!socketOk && QSqlDatabase::contains("DB") && QSqlDatabase::database("DB").isOpen()) {
        QSqlQuery qIp(QSqlDatabase::database("DB"));
        qIp.prepare("SELECT ip FROM tiendas WHERE LOWER(TRIM(nombre)) = LOWER(TRIM(?)) LIMIT 1");
        qIp.addBindValue(nombreConexion);
        if (qIp.exec() && qIp.next()) {
            QString ipTabla = qIp.value(0).toString().trimmed();
            if (!ipTabla.isEmpty() && ipTabla != host) {
                // Abortar el intento anterior antes de conectar al host alternativo
                sockTest.abort();
                sockTest.connectToHost(ipTabla, portInt);
                if (sockTest.waitForConnected(1500)) {
                    host = ipTabla;
                    socketOk = true;
                }
            }
        }
    }
    sockTest.disconnectFromHost();

    if (!socketOk) {
        qWarning() << "[Conexión Remota]" << nombreConexion << "no accesible en" << host << ":" << portInt;
        return false;
    }

    QSqlDatabase db = QSqlDatabase::contains(nombreConexion)
                          ? QSqlDatabase::database(nombreConexion)
                          : QSqlDatabase::addDatabase("QMYSQL", nombreConexion);
    if (db.isOpen()) {
        db.close();
    }
    QString opts =
        "MYSQL_OPT_CONNECT_TIMEOUT=3;MYSQL_OPT_READ_TIMEOUT=10;MYSQL_OPT_WRITE_TIMEOUT=10";
    // Si se indica un fichero CA, activar SSL para MySQL/MariaDB
    if (!sslCa.isEmpty()) {
        opts += ";SSL_CA=" + sslCa;
    }
    db.setConnectOptions(opts);
    db.setHostName(host);
    db.setDatabaseName(baseDatos);
    db.setUserName(usuario);
    db.setPassword(clave);
    db.setPort(portInt);

    if (!db.open()) {
        qWarning() << "[Conexión Remota] No se pudo abrir la BD para" << nombreConexion << ":" << db.lastError().text();
        return false;
    }

    return true;
}

#endif // CONEXION_H

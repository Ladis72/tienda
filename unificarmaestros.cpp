#include "unificarmaestros.h"
#include "ui_unificarmaestros.h"
#include <QSqlQuery>
#include <QSqlRecord>
#include <QSqlError>
#include <QMessageBox>
#include <QInputDialog>
#include <QDebug>
#include <QStyle>
#include "base_datos.h"
#include "skip_sync_guard.h"

UnificarMaestros::UnificarMaestros(const UnificarMaestrosConfig &config, QWidget *parent) :
    QDialog(parent),
    ui(new Ui::UnificarMaestros),
    m_config(config)
{
    qDebug() << "[UnificarMaestros] Iniciando constructor para tabla:" << m_config.tablaMaestra;
    ui->setupUi(this);
    setWindowTitle(m_config.titulo);
    ui->labelTitle->setText(m_config.titulo);

    modelo = new QSqlQueryModel(this);
    proxyModel = new QSortFilterProxyModel(this);
    proxyModel->setSourceModel(modelo);
    proxyModel->setFilterCaseSensitivity(Qt::CaseInsensitive);
    // Filtrar simultáneamente en todas las columnas visibles
    proxyModel->setFilterKeyColumn(-1);
    ui->tableView->setModel(proxyModel);
    ui->tableView->setSortingEnabled(true);

    // Ajustes visuales
    ui->tableView->setAlternatingRowColors(true);
    ui->tableView->setSelectionBehavior(QAbstractItemView::SelectRows);
    ui->tableView->setSelectionMode(QAbstractItemView::MultiSelection);

    if (m_config.tablaMaestra == QLatin1String("clientes")) {
        resize(1120, 640);
    }

    // Iconos
    ui->pushButtonFusionar->setIcon(style()->standardIcon(QStyle::SP_DialogApplyButton));
    ui->pushButtonRenombrar->setIcon(style()->standardIcon(QStyle::SP_FileDialogContentsView));
    ui->pushButtonCerrar->setIcon(style()->standardIcon(QStyle::SP_DialogCloseButton));

    qDebug() << "[UnificarMaestros] Constructor finalizado. Llamando a refrescarTabla().";
    refrescarTabla();
}

UnificarMaestros::~UnificarMaestros()
{
    qDebug() << "[UnificarMaestros] Destructor llamado.";
    delete ui;
}

void UnificarMaestros::refrescarTabla()
{
    qDebug() << "[UnificarMaestros] Entrando en refrescarTabla()";
    
    QSqlDatabase db = QSqlDatabase::database(conf->getConexionLocal());
    if (!db.isOpen()) {
        qDebug() << "[UnificarMaestros] ERROR: La conexión local no está abierta.";
        return;
    }

    QString sql;
    const bool esClientes = (m_config.tablaMaestra == QLatin1String("clientes"));
    if (esClientes) {
        // Para clientes mostramos todos los datos clave para distinguir duplicados homónimos
        sql = QStringLiteral(
            "SELECT f.idCliente AS 'ID', "
            "       COALESCE(f.nombre, '') AS 'Nombre', "
            "       COALESCE(f.apellidos, '') AS 'Apellidos', "
            "       COALESCE(f.nif, '') AS 'NIF', "
            "       COALESCE(f.telefono, '') AS 'Teléfono', "
            "       COALESCE(f.mail, '') AS 'Email', "
            "       COALESCE(f.localidad, '') AS 'Localidad', "
            "       CASE WHEN COALESCE(f.wc_customer_id, 0) > 0 "
            "            THEN CONCAT('#', f.wc_customer_id) "
            "            ELSE '' END AS 'Web', "
            "       ((SELECT COUNT(*) FROM tickets WHERE cliente = f.idCliente) + "
            "        (SELECT COUNT(*) FROM ticketss WHERE cliente = f.idCliente)) AS 'Tickets' "
            "FROM clientes f "
            "ORDER BY f.nombre ASC, f.apellidos ASC");
    } else {
        // Construir la query dinámica para el resto de tablas maestras.
        // Mostramos el conteo de la primera dependencia si existe.
        QString subqueryArt = "0";
        QString labelDep = "N/A";
        if (!m_config.dependencias.isEmpty()) {
            const auto &dep = m_config.dependencias.first();
            QString colOrigen = dep.campoMaestroOrigen.isEmpty() ? m_config.campoId : dep.campoMaestroOrigen;
            subqueryArt = QString("(SELECT count(*) FROM %1 WHERE %2 = f.%3)").arg(dep.tabla, dep.campo, colOrigen);
            labelDep = "Uso"; // Genérico para "Artículos", "Tickets", etc.
            if (dep.tabla == "articulos") labelDep = "Artículos";
        }

        sql = QString("SELECT f.%1, f.%2 as 'Nombre', %3 as '%4' "
                      "FROM %5 f ORDER BY f.%2 ASC")
                  .arg(m_config.campoId, m_config.campoNombre, subqueryArt, labelDep, m_config.tablaMaestra);
    }

    qDebug() << "[UnificarMaestros] Ejecutando SQL de refresco:" << sql;
    modelo->setQuery(sql, db);

    if (modelo->lastError().isValid()) {
        qDebug() << "[UnificarMaestros] Error refrescando maestros:" << modelo->lastError().text();
    }

    qDebug() << "[UnificarMaestros] Tabla refrescada con" << modelo->rowCount() << "filas.";

    if (esClientes) {
        ui->tableView->resizeColumnsToContents();
        ui->tableView->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
        ui->tableView->horizontalHeader()->setStretchLastSection(false);
        ui->tableView->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
        ui->tableView->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
        ui->tableView->horizontalHeader()->setSectionResizeMode(5, QHeaderView::Stretch);
    } else {
        ui->tableView->setColumnWidth(0, 60);  // ID
        ui->tableView->setColumnWidth(2, 90);  // Conteo
        ui->tableView->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    }
}

void UnificarMaestros::on_pushButtonFusionar_clicked()
{
    QModelIndexList seleccion = ui->tableView->selectionModel()->selectedRows();
    
    if (seleccion.count() < 2) {
        QMessageBox::warning(this, tr("Atención"), tr("Por favor, seleccione al menos dos elementos para fusionar."));
        return;
    }

    // 1. Identificar IDs y etiquetas unívocas mapeando desde el proxy al modelo origen
    QList<int> ids;
    QStringList nombres;
    const bool esClientes = (m_config.tablaMaestra == QLatin1String("clientes"));
    for (const QModelIndex &idx : seleccion) {
        const QModelIndex srcIdx = proxyModel->mapToSource(idx);
        const int fila = srcIdx.row();
        const int idReg = modelo->data(modelo->index(fila, 0)).toInt();
        const QString nomReg = modelo->data(modelo->index(fila, 1)).toString().trimmed();
        ids << idReg;

        if (esClientes) {
            const QString apellidos = modelo->data(modelo->index(fila, 2)).toString().trimmed();
            const QString nif = modelo->data(modelo->index(fila, 3)).toString().trimmed();
            const QString tel = modelo->data(modelo->index(fila, 4)).toString().trimmed();
            const QString email = modelo->data(modelo->index(fila, 5)).toString().trimmed();
            const QString web = modelo->data(modelo->index(fila, 7)).toString().trimmed();

            QStringList partes;
            partes << (apellidos.isEmpty() ? nomReg : QString("%1 %2").arg(nomReg, apellidos));
            if (!tel.isEmpty()) partes << QString("Tel: %1").arg(tel);
            if (!email.isEmpty()) partes << QString("Email: %1").arg(email);
            if (!nif.isEmpty()) partes << QString("NIF: %1").arg(nif);
            if (!web.isEmpty()) partes << QString("Web: %1").arg(web);
            nombres << QString("%1 (ID: %2)").arg(partes.join(" | ")).arg(idReg);
        } else {
            nombres << QString("%1 (ID: %2)").arg(nomReg).arg(idReg);
        }
    }

    // 2. Preguntar cuál sobrevive
    bool ok;
    QString item = QInputDialog::getItem(this, tr("Seleccionar Destino"),
                                         tr("Seleccione el registro que desea conservar (ganador):"),
                                         nombres, 0, false, &ok);
    
    if (!ok) return;

    int indiceGanador = nombres.indexOf(item);
    if (indiceGanador < 0 || indiceGanador >= ids.size()) return;
    int idGanador = ids.takeAt(indiceGanador);
    QList<int> idsPerdedores = ids;

    // 3. Confirmación final
    if (QMessageBox::question(this, tr("Confirmar Fusión"),
                             tr("Se van a fusionar %1 registros en '%2'.\n\n"
                                "Todos los datos dependientes pasarán al ganador y los registros originales serán BORRADOS localmente y en la nube.\n"
                                "¿Desea continuar?").arg(seleccion.count()).arg(item),
                             QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes) {
        return;
    }

    // 4. Ejecutar
    if (ejecutarFusion(idGanador, idsPerdedores)) {
        QMessageBox::information(this, tr("Éxito"), tr("La fusión se ha realizado correctamente."));
        refrescarTabla();
    }
}

bool UnificarMaestros::ejecutarFusion(int idGanador, const QList<int> &idsPerdedores)
{
    QSqlDatabase db = QSqlDatabase::database(conf->getConexionLocal());
    // Evitar que las actualizaciones masivas de tablas históricas disparen cientos de
    // entradas en sync_cola; la fusión se propaga limpiamente mediante sync_unificaciones.
    SkipSyncGuard guard(conf->getConexionLocal());
    
    if (!db.transaction()) {
        QMessageBox::critical(this, tr("Error"), tr("No se pudo iniciar la transacción: ") + db.lastError().text());
        return false;
    }

    QSqlQuery q(db);

    // 0) En unificación de clientes, conservar y fusionar datos de contacto, origen web,
    //    wc_customer_id, país y bloque completo de envío alternativo antes de borrar perdedores.
    if (m_config.tablaMaestra == QLatin1String("clientes")) {
        auto textoLimpio = [](const QSqlRecord &rec, const char *col) -> QString {
            const int idx = rec.indexOf(QLatin1String(col));
            return (idx >= 0 && !rec.value(idx).isNull()) ? rec.value(idx).toString().trimmed() : QString();
        };
        auto enteroPos = [](const QSqlRecord &rec, const char *col) -> int {
            const int idx = rec.indexOf(QLatin1String(col));
            return (idx >= 0 && !rec.value(idx).isNull()) ? rec.value(idx).toInt() : 0;
        };
        auto tieneEnvio = [&textoLimpio](const QSqlRecord &rec) -> bool {
            return !textoLimpio(rec, "envio_direccion").isEmpty() ||
                   !textoLimpio(rec, "envio_nombre").isEmpty();
        };
        auto nullableTexto = [](const QString &v) -> QVariant {
            return v.isEmpty() ? QVariant(QMetaType(QMetaType::QString)) : QVariant(v);
        };

        QSqlQuery qGan(db);
        qGan.prepare("SELECT * FROM clientes WHERE idCliente = ?");
        qGan.addBindValue(idGanador);
        if (!qGan.exec() || !qGan.first()) {
            db.rollback();
            QMessageBox::critical(this, tr("Error SQL"),
                                  tr("No se pudo leer el cliente ganador antes de fusionar:\n") + qGan.lastError().text());
            return false;
        }
        const QSqlRecord recGan = qGan.record();

        QString direccion = textoLimpio(recGan, "direccion");
        QString cp = textoLimpio(recGan, "cp");
        QString localidad = textoLimpio(recGan, "localidad");
        QString provincia = textoLimpio(recGan, "provincia");
        QString nif = textoLimpio(recGan, "nif");
        QString telefono = textoLimpio(recGan, "telefono");
        QString telefono2 = textoLimpio(recGan, "telefono2");
        QString mail = textoLimpio(recGan, "mail");
        QString pais = textoLimpio(recGan, "pais").toUpper().left(2);
        bool origenWeb = (enteroPos(recGan, "origen_web") != 0);
        int wcCustomerId = enteroPos(recGan, "wc_customer_id");

        bool ganadorTieneEnvio = tieneEnvio(recGan);
        QString envioNombre = textoLimpio(recGan, "envio_nombre");
        QString envioDireccion = textoLimpio(recGan, "envio_direccion");
        QString envioCp = textoLimpio(recGan, "envio_cp");
        QString envioLocalidad = textoLimpio(recGan, "envio_localidad");
        QString envioProvincia = textoLimpio(recGan, "envio_provincia");
        QString envioPais = textoLimpio(recGan, "envio_pais").toUpper().left(2);
        QString envioTelefono = textoLimpio(recGan, "envio_telefono");

        if (!idsPerdedores.isEmpty()) {
            QStringList phPerd;
            for (int i = 0; i < idsPerdedores.size(); ++i) phPerd << "?";
            QSqlQuery qPerd(db);
            qPerd.prepare(QString("SELECT * FROM clientes WHERE idCliente IN (%1)").arg(phPerd.join(",")));
            for (int idP : idsPerdedores) qPerd.addBindValue(idP);
            if (!qPerd.exec()) {
                db.rollback();
                QMessageBox::critical(this, tr("Error SQL"),
                                      tr("No se pudieron leer los clientes duplicados:\n") + qPerd.lastError().text());
                return false;
            }
            while (qPerd.next()) {
                const QSqlRecord recP = qPerd.record();
                if (direccion.isEmpty()) direccion = textoLimpio(recP, "direccion");
                if (cp.isEmpty()) cp = textoLimpio(recP, "cp");
                if (localidad.isEmpty()) localidad = textoLimpio(recP, "localidad");
                if (provincia.isEmpty()) provincia = textoLimpio(recP, "provincia");
                if (nif.isEmpty()) nif = textoLimpio(recP, "nif");
                if (telefono.isEmpty()) telefono = textoLimpio(recP, "telefono");
                if (telefono2.isEmpty()) telefono2 = textoLimpio(recP, "telefono2");
                if (mail.isEmpty()) mail = textoLimpio(recP, "mail");
                if (pais.isEmpty()) {
                    const QString pPerd = textoLimpio(recP, "pais").toUpper().left(2);
                    if (!pPerd.isEmpty()) pais = pPerd;
                }
                if (enteroPos(recP, "origen_web") != 0) origenWeb = true;
                if (wcCustomerId <= 0) {
                    const int wcPerd = enteroPos(recP, "wc_customer_id");
                    if (wcPerd > 0) wcCustomerId = wcPerd;
                }
                // Copiar el bloque completo de envío alternativo solo si el ganador carece de él
                if (!ganadorTieneEnvio && tieneEnvio(recP)) {
                    envioNombre = textoLimpio(recP, "envio_nombre");
                    envioDireccion = textoLimpio(recP, "envio_direccion");
                    envioCp = textoLimpio(recP, "envio_cp");
                    envioLocalidad = textoLimpio(recP, "envio_localidad");
                    envioProvincia = textoLimpio(recP, "envio_provincia");
                    envioPais = textoLimpio(recP, "envio_pais").toUpper().left(2);
                    envioTelefono = textoLimpio(recP, "envio_telefono");
                    ganadorTieneEnvio = true;
                }
            }
        }
        if (pais.isEmpty()) pais = QStringLiteral("ES");

        QSqlQuery qUpdGan(db);
        qUpdGan.prepare(
            "UPDATE clientes SET "
            "direccion = ?, cp = ?, localidad = ?, provincia = ?, nif = ?, "
            "telefono = ?, telefono2 = ?, mail = ?, pais = ?, origen_web = ?, "
            "envio_nombre = ?, envio_direccion = ?, envio_cp = ?, envio_localidad = ?, "
            "envio_provincia = ?, envio_pais = ?, envio_telefono = ?, wc_customer_id = ? "
            "WHERE idCliente = ?");
        qUpdGan.addBindValue(nullableTexto(direccion));
        qUpdGan.addBindValue(nullableTexto(cp));
        qUpdGan.addBindValue(nullableTexto(localidad));
        qUpdGan.addBindValue(nullableTexto(provincia));
        qUpdGan.addBindValue(nullableTexto(nif));
        qUpdGan.addBindValue(telefono);
        qUpdGan.addBindValue(telefono2);
        qUpdGan.addBindValue(nullableTexto(mail));
        qUpdGan.addBindValue(pais);
        qUpdGan.addBindValue(origenWeb ? 1 : 0);
        qUpdGan.addBindValue(nullableTexto(envioNombre));
        qUpdGan.addBindValue(nullableTexto(envioDireccion));
        qUpdGan.addBindValue(nullableTexto(envioCp));
        qUpdGan.addBindValue(nullableTexto(envioLocalidad));
        qUpdGan.addBindValue(nullableTexto(envioProvincia));
        qUpdGan.addBindValue(nullableTexto(envioPais));
        qUpdGan.addBindValue(nullableTexto(envioTelefono));
        qUpdGan.addBindValue(wcCustomerId > 0 ? QVariant(wcCustomerId)
                                              : QVariant(QMetaType(QMetaType::Int)));
        qUpdGan.addBindValue(idGanador);
        if (!qUpdGan.exec()) {
            db.rollback();
            QMessageBox::critical(this, tr("Error SQL"),
                                  tr("Error fusionando los datos en el cliente ganador:\n") + qUpdGan.lastError().text());
            return false;
        }

        // SkipSyncGuard desactiva los triggers; encolar explícitamente el UPDATE del ganador
        // para que los campos fusionados se propaguen a nubeCervantes y al resto de tiendas.
        QSqlQuery qColaGan(db);
        qColaGan.prepare("INSERT INTO sync_cola (tabla, id_registro, accion) VALUES ('clientes', ?, 'UPDATE')");
        qColaGan.addBindValue(QString::number(idGanador));
        if (!qColaGan.exec()) {
            db.rollback();
            QMessageBox::critical(this, tr("Error SQL"),
                                  tr("No se pudo encolar la actualización del cliente ganador en sync_cola:\n") + qColaGan.lastError().text());
            return false;
        }
    }

    // A) Mover dependencias en cascada
    for (const auto &dep : m_config.dependencias) {
        // Los identificadores de tabla/campo provienen de la configuración
        // (constantes en código, whitelist). Todos los VALORES se pasan como
        // parámetros enlazados para evitar inyección SQL.
        QVariant valorGanador;
        QStringList valoresPerdedores;

        if (dep.campoMaestroOrigen.isEmpty()) {
            // Caso estándar: por ID numérico
            valorGanador = idGanador;
            for (int idPerdedor : idsPerdedores) valoresPerdedores << QString::number(idPerdedor);
        } else {
            // Caso especial: por otro campo (ej: login/usuario)
            // 1. Obtener valor del ganador
            q.prepare(QString("SELECT %1 FROM %2 WHERE %3 = ?")
                      .arg(dep.campoMaestroOrigen, m_config.tablaMaestra, m_config.campoId));
            q.addBindValue(idGanador);
            if (!q.exec() || !q.first()) {
                db.rollback();
                QMessageBox::critical(this, tr("Error"), tr("No se pudo obtener el valor de '%1' para el ganador.").arg(dep.campoMaestroOrigen));
                return false;
            }
            valorGanador = q.value(0);

            // 2. Obtener valores de los perdedores
            QStringList idsPerdedoresSql;
            for (int idPerdedor : idsPerdedores) idsPerdedoresSql << QString::number(idPerdedor);
            q.prepare(QString("SELECT %1 FROM %2 WHERE %3 IN (%4)")
                      .arg(dep.campoMaestroOrigen, m_config.tablaMaestra, m_config.campoId,
                           idsPerdedoresSql.join(",")));
            if (!q.exec()) {
                db.rollback();
                return false;
            }
            while (q.next()) valoresPerdedores << q.value(0).toString();
        }

        if (valoresPerdedores.isEmpty()) continue;

        // Construir placeholders para la lista de valores perdedores
        QStringList placeholders;
        for (int i = 0; i < valoresPerdedores.size(); ++i) placeholders << "?";
        QString sqlUpd = QString("UPDATE %1 SET %2 = ? WHERE %2 IN (%3)")
                         .arg(dep.tabla, dep.campo, placeholders.join(","));

        q.prepare(sqlUpd);
        q.addBindValue(valorGanador);
        for (const QString &vp : valoresPerdedores) q.addBindValue(vp);

        if (!q.exec()) {
            db.rollback();
            QMessageBox::critical(this, tr("Error SQL"), tr("Error actualizando dependencias en %1:\n").arg(dep.tabla) + q.lastError().text());
            return false;
        }
    }

    // B) Borrar registros perdedores
    QStringList placeholdersDel;
    for (int i = 0; i < idsPerdedores.size(); ++i) placeholdersDel << "?";
    QSqlQuery qDel(db);
    qDel.prepare(QString("DELETE FROM %1 WHERE %2 IN (%3)")
                 .arg(m_config.tablaMaestra, m_config.campoId, placeholdersDel.join(",")));
    for (int idPerdedor : idsPerdedores) qDel.addBindValue(idPerdedor);
    if (!qDel.exec()) {
        db.rollback();
        QMessageBox::critical(this, tr("Error SQL"), tr("Error eliminando registros obsoletos:\n") + qDel.lastError().text());
        return false;
    }

    // C) Registrar la unificación para propagar a otras tiendas. Se hace dentro
    // de la misma transacción: si falla el registro, la fusión se revierte y
    // nunca queda aplicada localmente sin estar propagada a la nube.
    QSqlQuery qSync(db);
    qSync.prepare("INSERT INTO sync_unificaciones (tabla, id_perdedor, id_ganador) VALUES (?, ?, ?)");
    qSync.addBindValue(m_config.tablaMaestra);
    for (int idPerdedor : idsPerdedores) {
        qSync.bindValue(1, QString::number(idPerdedor));
        qSync.bindValue(2, QString::number(idGanador));
        if (!qSync.exec()) {
            db.rollback();
            QMessageBox::critical(this, tr("Error SQL"),
                                  tr("No se pudo registrar la unificación en sync_unificaciones:\n") + qSync.lastError().text());
            return false;
        }
    }

    if (!db.commit()) {
        QMessageBox::critical(this, tr("Error"), tr("No se pudo confirmar (commit) la transacción."));
        return false;
    }
    return true;
}

void UnificarMaestros::on_pushButtonRenombrar_clicked()
{
    QModelIndexList seleccion = ui->tableView->selectionModel()->selectedRows();
    if (seleccion.isEmpty()) {
        QMessageBox::warning(this, tr("Atención"), tr("Por favor, seleccione un elemento para renombrar."));
        return;
    }

    const QModelIndex srcIdx = proxyModel->mapToSource(seleccion.at(0));
    int id = modelo->data(modelo->index(srcIdx.row(), 0)).toInt();
    QString nombreActual = modelo->data(modelo->index(srcIdx.row(), 1)).toString();

    bool ok;
    QString nuevoNombre = QInputDialog::getText(this, tr("Renombrar"),
                                                tr("Nuevo nombre para '%1':").arg(nombreActual),
                                                QLineEdit::Normal, nombreActual, &ok);
    
    if (ok && !nuevoNombre.isEmpty() && nuevoNombre != nombreActual) {
        QSqlQuery q(QSqlDatabase::database(conf->getConexionLocal()));
        q.prepare(QString("UPDATE %1 SET %2 = :nombre WHERE %3 = :id")
                  .arg(m_config.tablaMaestra, m_config.campoNombre, m_config.campoId));
        q.bindValue(":nombre", nuevoNombre);
        q.bindValue(":id", id);
        
        if (q.exec()) {
            refrescarTabla();
        } else {
            QMessageBox::critical(this, tr("Error"), tr("No se pudo actualizar el nombre:\n") + q.lastError().text());
        }
    }
}

void UnificarMaestros::on_lineEditBuscar_textChanged(const QString &texto)
{
    if (proxyModel) {
        proxyModel->setFilterFixedString(texto.trimmed());
    }
}

void UnificarMaestros::on_pushButtonCerrar_clicked()
{
    accept();
}

UnificarMaestrosConfig UnificarMaestrosConfig::configParaTabla(const QString &tabla)
{
    if (tabla == "familias") return paraFamilias();
    if (tabla == "fabricantes") return paraFabricantes();
    if (tabla == "proveedores") return paraProveedores();
    if (tabla == "clientes") return paraClientes();
    if (tabla == "fpago") return paraFormasPago();
    if (tabla == "formatos") return paraFormatos();
    if (tabla == "motivosEntrada") return paraMotivosEntrada();
    if (tabla == "usuarios") return paraUsuarios();
    if (tabla == "articulos") return paraArticulos();
    
    // Default / fallback (incluye campoNif vacío para inicializar dependencias)
    return { "", tabla, "id", "", "", {} };
}

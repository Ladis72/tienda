#include "verfacturas.h"
#include <QBrush>
#include <QColor>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFont>
#include <QHash>
#include <QItemSelectionModel>
#include <QLabel>
#include <QMessageBox>
#include <QScrollBar>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QStandardItem>
#include <QStandardItemModel>
#include <QTextEdit>
#include <QVBoxLayout>
#include "conexion.h"
#include "dialogcambiarproveedor.h"
#include "dialogconvertirdocumento.h"
#include "enlacetabla.h"
#include "imprimirfacturaproveedor.h"
#include "syncmanager.h"
#include "ui_verfacturas.h"

namespace {

/// Roles personalizados almacenados en el ítem de la columna 0 para identificar unívocamente cada fila
enum FacturaItemRole {
    RoleIdLocal = Qt::UserRole + 1,
    RoleIdTienda = Qt::UserRole + 2,
    RoleIdProveedor = Qt::UserRole + 3,
    RolePagada = Qt::UserRole + 4,
    RoleNumFactura = Qt::UserRole + 5
};

/**
 * @brief Ítem de tabla numérico que mantiene formato decimal legible y ordena estrictamente por valor numérico.
 */
class NumericFacturaItem : public QStandardItem
{
public:
    explicit NumericFacturaItem(double valor)
        : QStandardItem(QString::number(valor, 'f', 2))
    {
        setData(valor, Qt::UserRole);
        setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
    }

    bool operator<(const QStandardItem &other) const override
    {
        QVariant v1 = data(Qt::UserRole);
        QVariant v2 = other.data(Qt::UserRole);
        if (v1.isValid() && v2.isValid()) {
            return v1.toDouble() < v2.toDouble();
        }
        return QStandardItem::operator<(other);
    }
};

} // namespace

VerFacturas::VerFacturas(QString docType, QWidget *parent)
    : QDialog(parent)
    , ui(new Ui::VerFacturas)
    , base(new baseDatos())
    , modeloTabla(nullptr)
    , m_inicializando(true)
{
    ui->setupUi(this);
    tipoDocumento = docType;

    // Ajustes de UI según el tipo de documento
    if (tipoDocumento == "verifactu_logs") {
        this->setWindowTitle(tr("Logs de Verifactu (Encadenamiento de Facturas)"));
        ui->labelTitle->setText(tr("Logs de Verifactu"));
        ui->labelOrigen->hide();
        ui->comboBoxOrigen->hide();
        ui->comboBoxTipoFecha->hide();
        ui->checkBoxTodasFechas->hide();
        ui->label_3->hide();
        ui->comboBoxProceedores->hide();
        ui->checkBoxTodosProveedores->hide();
        ui->labelEstado->hide();
        ui->comboBoxEstadoPago->hide();
        ui->labelBuscar->hide();
        ui->lineEditBuscarDoc->hide();
        ui->pushButtonVerPendientes->hide();
        ui->summaryFrame->hide();
        ui->pushButtonVerFactura->hide();
        ui->pushButtonPagar->hide();
        ui->pushButtonEditar->hide();
        ui->pushButtonCambiarProveedor->hide();
        ui->pushButtonConvertir->hide();
    } else if (tipoDocumento == "facturas") {
        this->setWindowTitle(tr("Listado y Control de Pagos de Facturas"));
        ui->labelTitle->setText(tr("Consulta de Facturas de Proveedor"));
        ui->pushButtonConvertir->setText(tr("Convertir en Albarán"));
        ui->pushButtonConvertir->setToolTip(tr("Convierte la factura seleccionada en un albarán"));
    } else {
        this->setWindowTitle(tr("Listado de Albaranes"));
        ui->labelTitle->setText(tr("Consulta de Albaranes de Proveedor"));
        ui->comboBoxTipoFecha->hide();
        ui->pushButtonVerPendientes->setText(tr("⏳ Sin Facturar"));
        ui->pushButtonVerPendientes->setToolTip(tr("Muestra todos los albaranes pendientes de facturar"));
        ui->pushButtonConvertir->setText(tr("Convertir en Factura"));
        ui->pushButtonConvertir->setToolTip(tr("Convierte el albarán seleccionado en una factura"));
        ui->pushButtonPagar->hide();
    }

    // Configurar selector Local / Nube (visible únicamente para administradores Rol 0)
    inicializarOrigenes();

    // Aplicar permisos granulares a los botones de acción del diálogo
    aplicarPermisos();

    // Configurar opciones de filtro por estado de pago / facturación
    configurarFiltrosEstado();

    // Cargar listado de proveedores desde la conexión activa
    llenarProveedores();

    // Reconciliar automáticamente albaranes o facturas locales pendientes
    if (tipoDocumento != "verifactu_logs") {
        base->reconciliarAlbaranesYFacturas(conf->getConexionLocal());
    }

    // Rango por defecto del último mes con formato obligatorio "yyyy-MM-dd"
    ui->dateEditDesde->setDisplayFormat("yyyy-MM-dd");
    ui->dateEditHasta->setDisplayFormat("yyyy-MM-dd");
    ui->dateEditDesde->setDate(QDate::currentDate().addMonths(-1));
    ui->dateEditHasta->setDate(QDate::currentDate());

    // El combo de proveedores arranca deshabilitado si "Todos" está marcado
    ui->comboBoxProceedores->setEnabled(!ui->checkBoxTodosProveedores->isChecked());

    connect(ui->lineEditBuscarDoc, &QLineEdit::returnPressed, this, &VerFacturas::on_pushButtonVer_clicked);
    connect(ui->lineEditBuscarDoc, &QLineEdit::textChanged, this, [this](const QString &text) {
        if (m_inicializando) {
            return;
        }
        if (text.trimmed().length() >= 3 || text.trimmed().isEmpty()) {
            llenarTabla();
        }
    });

    m_inicializando = false;

    // Llenar la tabla inicialmente con los documentos del último mes
    llenarTabla();
    actualizarTextoBotonPagar();

    // Enlace clicable al proveedor en facturas y albaranes
    if (tipoDocumento != "tickets" && tipoDocumento != "verifactu_logs") {
        EnlaceTabla::instalar(
            ui->tableView,
            2,
            TipoFichaEnlace::Proveedor,
            [](const QModelIndex &idx) {
                return idx.siblingAtColumn(0).data(RoleIdProveedor).toString().trimmed();
            },
            this);
    }

    idFactura = "";
}

VerFacturas::~VerFacturas()
{
    delete base;
    delete ui;
}

/**
 * @brief Configura el selector de ámbito Local vs Remoto/Nube.
 * Solo los administradores (Rol 0) pueden consultar datos de la nube / otras tiendas.
 */
void VerFacturas::inicializarOrigenes()
{
    ui->comboBoxOrigen->blockSignals(true);
    ui->comboBoxOrigen->clear();
    m_nombresTiendas.clear();

    ui->comboBoxOrigen->addItem(tr("💾 Tienda Local"), QVariant(-1));

    bool esAdmin = (conf && conf->getRol() == 0);
    if (!esAdmin || tipoDocumento == "verifactu_logs") {
        ui->labelOrigen->hide();
        ui->comboBoxOrigen->hide();
        ui->comboBoxOrigen->blockSignals(false);
        return;
    }

    ui->labelOrigen->show();
    ui->comboBoxOrigen->show();

    // Asegurar conexión a la nube si está configurada
    bool nubeLista = QSqlDatabase::contains(SyncManager::CONEXION_NUBE) &&
                     QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen();
    if (!nubeLista && SyncManager::instance()) {
        nubeLista = SyncManager::instance()->conectarNube();
    }

    if (nubeLista) {
        ui->comboBoxOrigen->addItem(tr("☁️ Nube: Todas las tiendas"), QVariant(0));
        QSqlQuery qT(QSqlDatabase::database(SyncManager::CONEXION_NUBE));
        if (qT.exec("SELECT id, nombre FROM tiendas ORDER BY id")) {
            while (qT.next()) {
                int idT = qT.value(0).toInt();
                QString nombreT = qT.value(1).toString().trimmed();
                if (!nombreT.isEmpty()) {
                    m_nombresTiendas[idT] = nombreT;
                    ui->comboBoxOrigen->addItem(tr("☁️ Nube: %1").arg(nombreT), QVariant(idT));
                }
            }
        }
    }

    // Cargar también los nombres de tienda desde local como respaldo
    if (m_nombresTiendas.isEmpty()) {
        QSqlQuery qLoc(QSqlDatabase::database(conf->getConexionLocal()));
        if (qLoc.exec("SELECT id, nombre FROM tiendas ORDER BY id")) {
            while (qLoc.next()) {
                m_nombresTiendas[qLoc.value(0).toInt()] = qLoc.value(1).toString().trimmed();
            }
        }
    }

    ui->comboBoxOrigen->blockSignals(false);
}

/**
 * @brief Rellena el desplegable de estados según se consulten facturas o albaranes.
 */
void VerFacturas::aplicarPermisos()
{
    if (!conf || !conf->permisos())
        return;

    ui->pushButtonPagar->setEnabled(conf->permisos()->tiene("facturas.pagar"));

    // Editar datos, cambiar proveedor y convertir documentos se controlan con facturas.editar
    const bool puedeEditar = conf->permisos()->tiene("facturas.editar");
    ui->pushButtonEditar->setEnabled(puedeEditar);
    ui->pushButtonCambiarProveedor->setEnabled(puedeEditar);
    ui->pushButtonConvertir->setEnabled(puedeEditar);
}

void VerFacturas::configurarFiltrosEstado()
{
    ui->comboBoxEstadoPago->blockSignals(true);
    ui->comboBoxEstadoPago->clear();

    if (tipoDocumento == "facturas") {
        ui->comboBoxEstadoPago->addItem(tr("Todas"), 0);
        ui->comboBoxEstadoPago->addItem(tr("⏳ Pendientes de pago"), 1);
        ui->comboBoxEstadoPago->addItem(tr("✅ Pagadas"), 2);
        ui->comboBoxEstadoPago->addItem(tr("⚠️ Vencidas (Pendientes)"), 3);
        ui->comboBoxEstadoPago->addItem(tr("📅 Vencen en 7 días"), 4);
        ui->comboBoxEstadoPago->addItem(tr("📅 Vencen en 30 días"), 5);
    } else if (tipoDocumento == "albaranes") {
        ui->comboBoxEstadoPago->addItem(tr("Todos"), 0);
        ui->comboBoxEstadoPago->addItem(tr("⏳ Pendientes de facturar"), 1);
        ui->comboBoxEstadoPago->addItem(tr("✅ Facturados"), 2);
    }

    ui->comboBoxEstadoPago->blockSignals(false);
}

bool VerFacturas::esModoNube() const
{
    if (!conf || conf->getRol() != 0 || tipoDocumento == "verifactu_logs") {
        return false;
    }
    return ui->comboBoxOrigen->currentData().toInt() >= 0;
}

int VerFacturas::idTiendaSeleccionada() const
{
    return ui->comboBoxOrigen->currentData().toInt();
}

QString VerFacturas::conexionActiva() const
{
    if (esModoNube() &&
        QSqlDatabase::contains(SyncManager::CONEXION_NUBE) &&
        QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen()) {
        return SyncManager::CONEXION_NUBE;
    }
    return conf->getConexionLocal();
}

void VerFacturas::llenarProveedores()
{
    if (tipoDocumento == "verifactu_logs") {
        return;
    }

    QString provActual = ui->comboBoxProceedores->currentText();
    ui->comboBoxProceedores->blockSignals(true);
    ui->comboBoxProceedores->clear();
    ui->comboBoxProceedores->addItems(base->listadoProveedores(conexionActiva()));

    if (!provActual.isEmpty()) {
        int idx = ui->comboBoxProceedores->findText(provActual);
        if (idx >= 0) {
            ui->comboBoxProceedores->setCurrentIndex(idx);
        }
    }
    ui->comboBoxProceedores->blockSignals(false);
}

void VerFacturas::llenarTabla()
{
    QString textoBuscar = ui->lineEditBuscarDoc->text().trimmed();
    fechaInicial = ui->dateEditDesde->date().toString("yyyy-MM-dd");
    fechaFinal = ui->dateEditHasta->date().toString("yyyy-MM-dd");
    bool todasFechas = ui->checkBoxTodasFechas->isChecked();

    if (!todasFechas && ui->dateEditDesde->date() > ui->dateEditHasta->date()) {
        QMessageBox::warning(this, tr("Error en la fecha"),
                             tr("La fecha inicial no puede ser posterior a la final."));
        return;
    }

    bool modoNube = esModoNube();
    QString connName = conexionActiva();
    QSqlDatabase db = QSqlDatabase::database(connName);
    if (!db.isOpen()) {
        QMessageBox::warning(this, tr("Sin conexión"),
                             tr("La base de datos seleccionada (%1) no está disponible.").arg(connName));
        return;
    }

    QSqlQuery consulta(db);

    // Cachear proveedores en memoria para evitar una consulta por cada fila y permitir buscar por nombre
    QHash<int, QString> mapaProveedores;
    QList<int> idsProvCoincidentes;
    if (tipoDocumento != "verifactu_logs") {
        QSqlQuery qProv(db);
        if (qProv.exec("SELECT idProveedor, nombre FROM proveedores")) {
            while (qProv.next()) {
                int idP = qProv.value(0).toInt();
                QString nomP = qProv.value(1).toString().trimmed();
                mapaProveedores[idP] = nomP;
                if (!textoBuscar.isEmpty() && nomP.contains(textoBuscar, Qt::CaseInsensitive)) {
                    idsProvCoincidentes.append(idP);
                }
            }
        }
    }

    if (tipoDocumento == "verifactu_logs") {
        // Se usa DATE_FORMAT para garantizar el formato 'yyyy-MM-dd' en Qt 6
        consulta.prepare("SELECT id, id_factura, DATE_FORMAT(fecha_hora, '%Y-%m-%d %H:%i:%s') AS fecha_hora_str, "
                         "hash_actual, usuario "
                         "FROM verifactu_logs "
                         "WHERE fecha_hora >= ? AND fecha_hora <= ? "
                         "ORDER BY id DESC");
        consulta.bindValue(0, fechaInicial + " 00:00:00");
        consulta.bindValue(1, fechaFinal + " 23:59:59");
    } else {
        QString tabla = modoNube
                            ? (tipoDocumento == "facturas" ? "facturas_nube" : "albaranes_nube")
                            : (tipoDocumento == "facturas" ? "facturas" : "albaranes");
        QString colId = modoNube ? "id_local" : "id";

        QStringList condiciones;
        QVariantList binds;

        if (modoNube && idTiendaSeleccionada() > 0) {
            condiciones << "id_tienda = ?";
            binds << idTiendaSeleccionada();
        }

        // Si el usuario escribe un texto de búsqueda y NO marcó explícitamente filtro de proveedor/fechas,
        // respetamos el check "Todas las fechas" o rango activo para que la búsqueda sea predecible
        if (!todasFechas) {
            QString colFecha = (tipoDocumento == "facturas" && ui->comboBoxTipoFecha->currentIndex() == 1)
                                   ? "vencimiento"
                                   : "fechaFactura";
            condiciones << QString("%1 >= ? AND %1 <= ?").arg(colFecha);
            binds << fechaInicial << fechaFinal;
        }

        if (!ui->checkBoxTodosProveedores->isChecked()) {
            idProveedor = base->idProveedor(ui->comboBoxProceedores->currentText(), connName);
            condiciones << "idProveedor = ?";
            binds << idProveedor.toInt();
        }

        int filtroEstado = ui->comboBoxEstadoPago->currentData().toInt();
        if (tipoDocumento == "facturas") {
            switch (filtroEstado) {
            case 1: // Pendientes de pago
                condiciones << "pagada = 0";
                break;
            case 2: // Pagadas
                condiciones << "pagada = 1";
                break;
            case 3: // Vencidas pendientes
                condiciones << "pagada = 0 AND vencimiento < CURDATE()";
                break;
            case 4: // Vencen en 7 días
                condiciones << "pagada = 0 AND vencimiento >= CURDATE() AND vencimiento <= DATE_ADD(CURDATE(), INTERVAL 7 DAY)";
                break;
            case 5: // Vencen en 30 días
                condiciones << "pagada = 0 AND vencimiento >= CURDATE() AND vencimiento <= DATE_ADD(CURDATE(), INTERVAL 30 DAY)";
                break;
            default:
                break;
            }
        } else {
            if (filtroEstado == 1) {
                condiciones << "facturada = 0";
            } else if (filtroEstado == 2) {
                condiciones << "facturada = 1";
            }
        }

        if (!textoBuscar.isEmpty()) {
            QStringList subOr;
            subOr << "nFactura LIKE ?" << "COALESCE(notas, '') LIKE ?";
            binds << ("%" + textoBuscar + "%") << ("%" + textoBuscar + "%");

            if (!idsProvCoincidentes.isEmpty()) {
                QStringList ph;
                for (int idP : idsProvCoincidentes) {
                    ph << "?";
                    binds << idP;
                }
                subOr << QString("idProveedor IN (%1)").arg(ph.join(","));
            }

            // Permitir buscar también por importe exacto/aproximado (aceptando coma o punto decimal)
            QString numStr = textoBuscar;
            numStr.replace(',', '.');
            bool esNum = false;
            double impBuscar = numStr.toDouble(&esNum);
            if (esNum) {
                subOr << "ABS(total - ?) < 0.015" << "ABS(totalBase - ?) < 0.015";
                binds << impBuscar << impBuscar;
            }

            condiciones << "(" + subOr.join(" OR ") + ")";
        }

        QString selectSql = QString("SELECT %1 AS id_reg, %2, nFactura, "
                                    "DATE_FORMAT(fechaFactura, '%Y-%m-%d') AS fecha_str, "
                                    "idProveedor, totalBase, totalIva, totalRe, total, notas")
                                .arg(colId, modoNube ? "id_tienda" : "0 AS id_tienda");

        if (tipoDocumento == "facturas") {
            selectSql += ", DATE_FORMAT(vencimiento, '%Y-%m-%d') AS vencimiento_str, pagada";
        } else {
            selectSql += ", facturada, idFactura";
        }

        selectSql += " FROM " + tabla;
        if (!condiciones.isEmpty()) {
            selectSql += " WHERE " + condiciones.join(" AND ");
        }

        // Ordenación práctica: si filtramos por vencimiento o pendientes, ordenar por vencimiento; si no, por fecha desc
        if (tipoDocumento == "facturas" && (filtroEstado == 3 || filtroEstado == 4 || filtroEstado == 5)) {
            selectSql += " ORDER BY vencimiento ASC, fechaFactura DESC";
        } else if (tipoDocumento == "facturas" && ui->comboBoxTipoFecha->currentIndex() == 1) {
            selectSql += " ORDER BY vencimiento DESC, id_reg DESC";
        } else {
            selectSql += " ORDER BY fechaFactura DESC, id_reg DESC";
        }

        consulta.prepare(selectSql);
        for (int i = 0; i < binds.size(); ++i) {
            consulta.bindValue(i, binds.at(i));
        }
    }

    if (!consulta.exec()) {
        qDebug() << "VerFacturas SQL error:" << consulta.lastError().text();
    }

    QStandardItemModel *nuevoModelo = new QStandardItemModel(this);
    int idTiendaLocal = conf ? conf->getIdTienda() : 1;
    QDate hoy = QDate::currentDate();

    // Contadores para la barra de resumen KPI
    int cntTotal = 0;
    double sumTotal = 0.0;
    int cntPendientes = 0;
    double sumPendientes = 0.0;
    int cntVencidas = 0;
    double sumVencidas = 0.0;
    int cntProx7 = 0;
    double sumProx7 = 0.0;
    int cntPagadas = 0;
    double sumPagadas = 0.0;

    if (tipoDocumento == "verifactu_logs") {
        int row = 0;
        while (consulta.next()) {
            nuevoModelo->setItem(row, 0, new QStandardItem(consulta.value("id_factura").toString()));
            nuevoModelo->setItem(row, 1, new QStandardItem(consulta.value("fecha_hora_str").toString()));
            nuevoModelo->setItem(row, 2, new QStandardItem(consulta.value("hash_actual").toString()));

            QString nombreUsuario = base->nombreUsusario(consulta.value("usuario").toString(),
                                                         conf->getConexionLocal());
            nuevoModelo->setItem(row, 3, new QStandardItem(nombreUsuario));
            row++;
        }
        nuevoModelo->setHorizontalHeaderLabels({"Nº Ticket", "Fecha / Hora", "Hash Encadenamiento", "Vendedor"});
    } else {
        int row = 0;
        while (consulta.next()) {
            int idLocal = consulta.value("id_reg").toInt();
            int idTienda = modoNube ? consulta.value("id_tienda").toInt() : idTiendaLocal;
            QString nFact = consulta.value("nFactura").toString();
            QString fechaFormateada = consulta.value("fecha_str").toString();
            int idProv = consulta.value("idProveedor").toInt();
            QString nombreProv = mapaProveedores.value(idProv);
            if (nombreProv.isEmpty()) {
                nombreProv = base->nombreProveedor(QString::number(idProv), connName);
            }

            double baseVal = consulta.value("totalBase").toDouble();
            double ivaVal = consulta.value("totalIva").toDouble();
            double reVal = consulta.value("totalRe").toDouble();
            double totalVal = consulta.value("total").toDouble();

            QStandardItem *itemDoc = new QStandardItem(nFact);
            itemDoc->setData(idLocal, RoleIdLocal);
            itemDoc->setData(idTienda, RoleIdTienda);
            itemDoc->setData(idProv, RoleIdProveedor);
            itemDoc->setData(nFact, RoleNumFactura);

            nuevoModelo->setItem(row, 0, itemDoc);
            nuevoModelo->setItem(row, 1, new QStandardItem(fechaFormateada));
            nuevoModelo->setItem(row, 2, new QStandardItem(nombreProv));
            nuevoModelo->setItem(row, 3, new NumericFacturaItem(baseVal));
            nuevoModelo->setItem(row, 4, new NumericFacturaItem(ivaVal));
            nuevoModelo->setItem(row, 5, new NumericFacturaItem(reVal));
            nuevoModelo->setItem(row, 6, new NumericFacturaItem(totalVal));

            cntTotal++;
            sumTotal += totalVal;

            if (tipoDocumento == "facturas") {
                QString vencFormateado = consulta.value("vencimiento_str").toString();
                int pagada = consulta.value("pagada").toInt();
                itemDoc->setData(pagada, RolePagada);

                QStandardItem *itemVenc = new QStandardItem(vencFormateado);
                itemVenc->setTextAlignment(Qt::AlignCenter);

                QString textoEstado;
                QColor colorTexto("#1e293b");
                QColor colorFondo;

                if (pagada == 1) {
                    textoEstado = tr("✅ Pagada");
                    colorTexto = QColor("#2e7d32");
                    colorFondo = QColor("#e8f5e9");
                    cntPagadas++;
                    sumPagadas += totalVal;
                } else {
                    cntPendientes++;
                    sumPendientes += totalVal;

                    QDate fechaVenc = QDate::fromString(vencFormateado, "yyyy-MM-dd");
                    if (fechaVenc.isValid()) {
                        qint64 dias = hoy.daysTo(fechaVenc);
                        if (dias < 0) {
                            textoEstado = tr("⚠️ Vencida (%1 d)").arg(-dias);
                            colorTexto = QColor("#c62828");
                            colorFondo = QColor("#ffebee");
                            cntVencidas++;
                            sumVencidas += totalVal;
                        } else if (dias == 0) {
                            textoEstado = tr("⚠️ Vence hoy");
                            colorTexto = QColor("#e65100");
                            colorFondo = QColor("#fff3e0");
                            cntProx7++;
                            sumProx7 += totalVal;
                        } else if (dias <= 7) {
                            textoEstado = tr("⏳ Vence en %1 d").arg(dias);
                            colorTexto = QColor("#ef6c00");
                            colorFondo = QColor("#fff8e1");
                            cntProx7++;
                            sumProx7 += totalVal;
                        } else {
                            textoEstado = tr("⏳ Pendiente (%1 d)").arg(dias);
                            colorTexto = QColor("#1565c0");
                        }
                    } else {
                        textoEstado = tr("⏳ Pendiente");
                        colorTexto = QColor("#1565c0");
                    }
                }

                QStandardItem *itemEstado = new QStandardItem(textoEstado);
                itemEstado->setData(pagada, Qt::UserRole);
                itemEstado->setTextAlignment(Qt::AlignCenter);
                itemEstado->setForeground(QBrush(colorTexto));
                if (colorFondo.isValid()) {
                    itemEstado->setBackground(QBrush(colorFondo));
                }
                QFont fBold = itemEstado->font();
                fBold.setBold(true);
                itemEstado->setFont(fBold);

                nuevoModelo->setItem(row, 7, itemVenc);
                nuevoModelo->setItem(row, 8, itemEstado);

                if (modoNube) {
                    QString nombreTienda = m_nombresTiendas.value(idTienda, tr("Tienda %1").arg(idTienda));
                    nuevoModelo->setItem(row, 9, new QStandardItem(nombreTienda));
                }
            } else {
                int facturada = consulta.value("facturada").toInt();
                QString idFacAsoc = consulta.value("idFactura").toString().trimmed();
                itemDoc->setData(facturada, RolePagada);

                QString textoFact;
                QColor colorTexto;
                if (facturada == 1 || (!idFacAsoc.isEmpty() && idFacAsoc != "0")) {
                    textoFact = (!idFacAsoc.isEmpty() && idFacAsoc != "0")
                                    ? tr("✅ Facturada (%1)").arg(idFacAsoc)
                                    : tr("✅ Facturada");
                    colorTexto = QColor("#2e7d32");
                    cntPagadas++;
                    sumPagadas += totalVal;
                } else {
                    textoFact = tr("⏳ Sin facturar");
                    colorTexto = QColor("#e65100");
                    cntPendientes++;
                    sumPendientes += totalVal;
                }
                QStandardItem *itemFact = new QStandardItem(textoFact);
                itemFact->setForeground(QBrush(colorTexto));
                QFont fBold = itemFact->font();
                fBold.setBold(true);
                itemFact->setFont(fBold);

                nuevoModelo->setItem(row, 7, itemFact);
                if (modoNube) {
                    QString nombreTienda = m_nombresTiendas.value(idTienda, tr("Tienda %1").arg(idTienda));
                    nuevoModelo->setItem(row, 8, new QStandardItem(nombreTienda));
                }
            }
            row++;
        }

        QStringList etiquetas;
        if (tipoDocumento == "facturas") {
            etiquetas << "Nº Factura" << "Fecha" << "Proveedor" << "Base" << "I.V.A" << "R.E."
                      << "Total" << "Vencimiento" << "Estado / Pago";
        } else {
            etiquetas << "Nº Albarán" << "Fecha" << "Proveedor" << "Base" << "I.V.A" << "R.E."
                      << "Total" << "Facturada";
        }
        if (modoNube) {
            etiquetas << "Tienda";
        }
        nuevoModelo->setHorizontalHeaderLabels(etiquetas);
    }

    // Actualizar barra de resumen KPI
    if (tipoDocumento == "facturas") {
        ui->labelResumenTotal->setText(
            tr("Total: %1 docs | %2 €").arg(cntTotal).arg(QString::number(sumTotal, 'f', 2)));
        ui->labelResumenPendientes->setText(
            tr("Pendientes: %1 docs | %2 €").arg(cntPendientes).arg(QString::number(sumPendientes, 'f', 2)));
        ui->labelResumenVencidas->setText(
            tr("Vencidas: %1 (%2 €) | Próx. 7d: %3 (%4 €)")
                .arg(cntVencidas)
                .arg(QString::number(sumVencidas, 'f', 2))
                .arg(cntProx7)
                .arg(QString::number(sumProx7, 'f', 2)));
        ui->labelResumenPagadas->setText(
            tr("Pagadas: %1 docs | %2 €").arg(cntPagadas).arg(QString::number(sumPagadas, 'f', 2)));
        ui->labelResumenVencidas->show();
    } else if (tipoDocumento == "albaranes") {
        ui->labelResumenTotal->setText(
            tr("Total: %1 albaranes | %2 €").arg(cntTotal).arg(QString::number(sumTotal, 'f', 2)));
        ui->labelResumenPendientes->setText(
            tr("Sin facturar: %1 | %2 €").arg(cntPendientes).arg(QString::number(sumPendientes, 'f', 2)));
        ui->labelResumenVencidas->hide();
        ui->labelResumenPagadas->setText(
            tr("Facturados: %1 | %2 €").arg(cntPagadas).arg(QString::number(sumPagadas, 'f', 2)));
    }

    // Desactivar ordenación temporalmente al sustituir el modelo para preservar el orden SQL inicial
    ui->tableView->setSortingEnabled(false);
    QStandardItemModel *modeloAnterior = modeloTabla;
    modeloTabla = nuevoModelo;
    ui->tableView->setModel(modeloTabla);
    delete modeloAnterior;
    ui->tableView->setSortingEnabled(true);
    ui->tableView->resizeColumnsToContents();

    if (ui->tableView->selectionModel()) {
        connect(ui->tableView->selectionModel(), &QItemSelectionModel::selectionChanged,
                this, &VerFacturas::actualizarTextoBotonPagar);
    }

    idFactura = "";
    datos.clear();
    actualizarTextoBotonPagar();
}

void VerFacturas::on_checkBoxTodosProveedores_clicked(bool checked)
{
    ui->comboBoxProceedores->setEnabled(!checked);
    if (!m_inicializando) {
        llenarTabla();
    }
}

void VerFacturas::on_checkBoxTodasFechas_toggled(bool checked)
{
    ui->dateEditDesde->setEnabled(!checked);
    ui->dateEditHasta->setEnabled(!checked);
    if (!m_inicializando) {
        llenarTabla();
    }
}

void VerFacturas::on_comboBoxOrigen_currentIndexChanged(int /*index*/)
{
    if (m_inicializando) {
        return;
    }
    llenarProveedores();
    llenarTabla();
}

void VerFacturas::on_comboBoxEstadoPago_currentIndexChanged(int /*index*/)
{
    if (!m_inicializando) {
        llenarTabla();
    }
}

void VerFacturas::on_comboBoxTipoFecha_currentIndexChanged(int /*index*/)
{
    if (!m_inicializando && !ui->checkBoxTodasFechas->isChecked()) {
        llenarTabla();
    }
}

void VerFacturas::on_pushButtonVer_clicked()
{
    idFactura = "";
    llenarTabla();
}

void VerFacturas::on_pushButtonVerPendientes_clicked()
{
    m_inicializando = true;
    ui->checkBoxTodasFechas->setChecked(true);
    ui->dateEditDesde->setEnabled(false);
    ui->dateEditHasta->setEnabled(false);
    int idxPend = ui->comboBoxEstadoPago->findData(1);
    if (idxPend >= 0) {
        ui->comboBoxEstadoPago->setCurrentIndex(idxPend);
    }
    m_inicializando = false;
    llenarTabla();
}

void VerFacturas::actualizarTextoBotonPagar()
{
    if (tipoDocumento != "facturas" || !modeloTabla) {
        return;
    }

    QModelIndexList filas;
    if (ui->tableView->selectionModel()) {
        filas = ui->tableView->selectionModel()->selectedRows();
    }
    if (filas.isEmpty() && ui->tableView->currentIndex().isValid()) {
        filas << modeloTabla->index(ui->tableView->currentIndex().row(), 0);
    }

    int totalSel = filas.size();
    int pagadasSel = 0;

    for (const QModelIndex &idx : filas) {
        QModelIndex idx0 = modeloTabla->index(idx.row(), 0);
        if (modeloTabla->data(idx0, RolePagada).toInt() == 1) {
            pagadasSel++;
        }
    }

    if (totalSel == 0) {
        ui->pushButtonPagar->setText(tr("Marcar Pagada"));
        ui->pushButtonPagar->setStyleSheet(
            "QPushButton { background-color: #2e7d32; color: white; font-weight: bold; border-radius: 4px; padding: 0 12px; }"
            "QPushButton:hover { background-color: #1b5e20; }");
    } else if (pagadasSel == totalSel) {
        ui->pushButtonPagar->setText(totalSel > 1
                                         ? tr("Marcar %1 Pendientes").arg(totalSel)
                                         : tr("Marcar Pendiente"));
        ui->pushButtonPagar->setStyleSheet(
            "QPushButton { background-color: #ef6c00; color: white; font-weight: bold; border-radius: 4px; padding: 0 12px; }"
            "QPushButton:hover { background-color: #e65100; }");
    } else {
        ui->pushButtonPagar->setText(totalSel > 1
                                         ? tr("Marcar %1 Pagadas").arg(totalSel)
                                         : tr("Marcar Pagada"));
        ui->pushButtonPagar->setStyleSheet(
            "QPushButton { background-color: #2e7d32; color: white; font-weight: bold; border-radius: 4px; padding: 0 12px; }"
            "QPushButton:hover { background-color: #1b5e20; }");
    }

    // Respetar permisos de edición tanto en modo Local como en modo Nube
    const bool puedeEditar =
        !conf || !conf->permisos() || conf->permisos()->tiene("facturas.editar");
    ui->pushButtonEditar->setEnabled(puedeEditar);
    ui->pushButtonCambiarProveedor->setEnabled(puedeEditar);
    ui->pushButtonConvertir->setEnabled(puedeEditar);
    ui->pushButtonCambiarProveedor->setToolTip(tr("Cambia el proveedor del documento seleccionado"));
    ui->pushButtonConvertir->setToolTip(tipoDocumento == "facturas"
                                            ? tr("Convierte la factura seleccionada en un albarán")
                                            : tr("Convierte el albarán seleccionado en una factura"));
}

/**
 * @brief Abre (o reutiliza) una conexión QSqlDatabase hacia la tienda indicada.
 */
QString VerFacturas::abrirConexionTienda(int idTienda, bool &esTemporal)
{
    esTemporal = false;
    int idTiendaLocal = conf ? conf->getIdTienda() : 1;
    if (!esModoNube() || idTienda <= 0 || idTienda == idTiendaLocal) {
        return conf->getConexionLocal();
    }

    QString nombreTienda = m_nombresTiendas.value(idTienda);
    if (!nombreTienda.isEmpty() &&
        QSqlDatabase::contains(nombreTienda) &&
        QSqlDatabase::database(nombreTienda).isOpen()) {
        return nombreTienda;
    }

    if (!QSqlDatabase::contains(SyncManager::CONEXION_NUBE) ||
        !QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen()) {
        return QString();
    }

    QSqlQuery qTienda(QSqlDatabase::database(SyncManager::CONEXION_NUBE));
    qTienda.prepare("SELECT ip, puerto, baseDatos, usuario, password, ssl_ca FROM tiendas WHERE id = ? LIMIT 1");
    qTienda.bindValue(0, idTienda);
    if (!qTienda.exec() || !qTienda.next()) {
        return QString();
    }

    QString host = qTienda.value("ip").toString().trimmed();
    QString puerto = qTienda.value("puerto").toString().trimmed();
    QString bd = qTienda.value("baseDatos").toString().trimmed();
    QString usr = qTienda.value("usuario").toString().trimmed();
    QString pwd = qTienda.value("password").toString();
    QString ssl = qTienda.value("ssl_ca").toString().trimmed();
    if (puerto.isEmpty() || puerto == "0") {
        puerto = "3306";
    }
    if (bd.isEmpty()) {
        bd = "tiendaNueva";
    }
    if (host.isEmpty() || usr.isEmpty()) {
        return QString();
    }

    QString tmpConn = QString("TMP_DOC_T%1").arg(idTienda);
    if (QSqlDatabase::contains(tmpConn)) {
        if (QSqlDatabase::database(tmpConn).isOpen()) {
            esTemporal = true;
            return tmpConn;
        }
        QSqlDatabase::removeDatabase(tmpConn);
    }

    if (createConnection(host, puerto, bd, usr, pwd, tmpConn, ssl)) {
        esTemporal = true;
        return tmpConn;
    }

    return QString();
}

void VerFacturas::cerrarConexionTienda(const QString &conn, bool esTemporal)
{
    if (!esTemporal || conn.isEmpty()) {
        return;
    }
    if (QSqlDatabase::contains(conn)) {
        {
            QSqlDatabase dbTmp = QSqlDatabase::database(conn);
            if (dbTmp.isOpen()) {
                dbTmp.close();
            }
        }
        QSqlDatabase::removeDatabase(conn);
    }
}

/**
 * @brief Actualiza el estado 'pagada' de una factura en la BD local y/o en la nube y tienda remota.
 */
bool VerFacturas::actualizarPagoFactura(int idTienda, int idLocal, const QString &nFact, int idProv, int nuevoEstadoPago)
{
    int idTiendaLocal = conf ? conf->getIdTienda() : 1;
    bool okAlguno = false;

    // 1. Si corresponde a la tienda local, actualizar primero en la BD local (dispara trigger sync_cola)
    if (!esModoNube() || idTienda == idTiendaLocal) {
        QSqlDatabase dbLoc = QSqlDatabase::database(conf->getConexionLocal());
        QSqlQuery qLoc(dbLoc);
        if (idLocal > 0) {
            qLoc.prepare("UPDATE facturas SET pagada = ? WHERE id = ?");
            qLoc.bindValue(0, nuevoEstadoPago);
            qLoc.bindValue(1, idLocal);
        } else {
            qLoc.prepare("UPDATE facturas SET pagada = ? WHERE nFactura = ? AND idProveedor = ?");
            qLoc.bindValue(0, nuevoEstadoPago);
            qLoc.bindValue(1, nFact);
            qLoc.bindValue(2, idProv);
        }
        if (qLoc.exec()) {
            okAlguno = true;
        } else {
            qWarning() << "VerFacturas: error actualizando pago local:" << qLoc.lastError().text();
        }
    }

    // 2. Actualizar en la nube si está disponible (necesario tanto en modo nube como para reflejo inmediato)
    if (QSqlDatabase::contains(SyncManager::CONEXION_NUBE) &&
        QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen()) {
        QSqlDatabase dbNube = QSqlDatabase::database(SyncManager::CONEXION_NUBE);
        QSqlQuery qNube(dbNube);
        if (idLocal > 0 && idTienda > 0) {
            qNube.prepare("UPDATE facturas_nube SET pagada = ? WHERE id_tienda = ? AND id_local = ?");
            qNube.bindValue(0, nuevoEstadoPago);
            qNube.bindValue(1, idTienda);
            qNube.bindValue(2, idLocal);
        } else {
            qNube.prepare("UPDATE facturas_nube SET pagada = ? WHERE id_tienda = ? AND nFactura = ? AND idProveedor = ?");
            qNube.bindValue(0, nuevoEstadoPago);
            qNube.bindValue(1, idTienda);
            qNube.bindValue(2, nFact);
            qNube.bindValue(3, idProv);
        }
        if (qNube.exec()) {
            okAlguno = true;
        } else {
            qWarning() << "VerFacturas: error actualizando pago en nube:" << qNube.lastError().text();
        }
    }

    // 3. Si es una tienda remota distinta de la local y somos admin en modo Nube, propagar a su BD de tienda
    if (esModoNube() && idTienda > 0 && idTienda != idTiendaLocal && conf && conf->getRol() == 0) {
        QString nombreTienda = m_nombresTiendas.value(idTienda);
        if (!nombreTienda.isEmpty() &&
            QSqlDatabase::contains(nombreTienda) &&
            QSqlDatabase::database(nombreTienda).isOpen()) {
            QSqlQuery qRem(QSqlDatabase::database(nombreTienda));
            qRem.prepare("UPDATE facturas SET pagada = ? WHERE id = ?");
            qRem.bindValue(0, nuevoEstadoPago);
            qRem.bindValue(1, idLocal);
            qRem.exec();
        } else if (QSqlDatabase::contains(SyncManager::CONEXION_NUBE) &&
                   QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen()) {
            // Intentar conexión puntual usando los datos de la tabla 'tiendas'
            QSqlQuery qTienda(QSqlDatabase::database(SyncManager::CONEXION_NUBE));
            qTienda.prepare("SELECT ip, puerto, baseDatos, usuario, password, ssl_ca FROM tiendas WHERE id = ? LIMIT 1");
            qTienda.bindValue(0, idTienda);
            if (qTienda.exec() && qTienda.next()) {
                QString host = qTienda.value("ip").toString().trimmed();
                QString puerto = qTienda.value("puerto").toString().trimmed();
                QString bd = qTienda.value("baseDatos").toString().trimmed();
                QString usr = qTienda.value("usuario").toString().trimmed();
                QString pwd = qTienda.value("password").toString();
                QString ssl = qTienda.value("ssl_ca").toString().trimmed();
                if (puerto.isEmpty() || puerto == "0") {
                    puerto = "3306";
                }
                if (bd.isEmpty()) {
                    bd = "tiendaNueva";
                }
                if (!host.isEmpty() && !usr.isEmpty()) {
                    QString tmpConn = QString("TMP_PAGO_T%1").arg(idTienda);
                    if (createConnection(host, puerto, bd, usr, pwd, tmpConn, ssl)) {
                        {
                            QSqlQuery qRem(QSqlDatabase::database(tmpConn));
                            qRem.prepare("UPDATE facturas SET pagada = ? WHERE id = ?");
                            qRem.bindValue(0, nuevoEstadoPago);
                            qRem.bindValue(1, idLocal);
                            if (!qRem.exec()) {
                                qWarning() << "VerFacturas: no se pudo propagar pago a tienda remota"
                                           << idTienda << ":" << qRem.lastError().text();
                            }
                            QSqlDatabase::database(tmpConn).close();
                        }
                        QSqlDatabase::removeDatabase(tmpConn);
                    }
                }
            }
        }
    }

    return okAlguno;
}

void VerFacturas::on_pushButtonPagar_clicked()
{
    // Comprobación defensiva del permiso de pago de facturas
    if (!conf || !conf->permisos() || !conf->permisos()->tiene("facturas.pagar")) {
        QMessageBox::warning(this, tr("Acceso denegado"),
                             tr("No tiene permiso para marcar facturas como pagadas."));
        return;
    }

    if (tipoDocumento != "facturas" || !modeloTabla) {
        return;
    }

    QModelIndexList filas;
    if (ui->tableView->selectionModel()) {
        filas = ui->tableView->selectionModel()->selectedRows();
    }
    if (filas.isEmpty() && ui->tableView->currentIndex().isValid()) {
        filas << modeloTabla->index(ui->tableView->currentIndex().row(), 0);
    }

    if (filas.isEmpty()) {
        QMessageBox::information(this, tr("Aviso"),
                                 tr("Seleccione una o varias facturas de la tabla primero."));
        return;
    }

    // Si todas las seleccionadas están pagadas, revertir a pendiente; si hay alguna pendiente, marcar pagadas
    int pagadasSel = 0;
    for (const QModelIndex &idx : filas) {
        QModelIndex idx0 = modeloTabla->index(idx.row(), 0);
        if (modeloTabla->data(idx0, RolePagada).toInt() == 1) {
            pagadasSel++;
        }
    }
    int nuevoEstado = (pagadasSel == filas.size()) ? 0 : 1;

    if (filas.size() > 1) {
        QString accionTxt = (nuevoEstado == 1) ? tr("pagadas") : tr("pendientes de pago");
        QMessageBox::StandardButton resp = QMessageBox::question(
            this, tr("Confirmar cambio masivo"),
            tr("¿Desea marcar las %1 facturas seleccionadas como %2?")
                .arg(filas.size())
                .arg(accionTxt),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes);
        if (resp != QMessageBox::Yes) {
            return;
        }
    }

    int actualizadas = 0;
    for (const QModelIndex &idx : filas) {
        QModelIndex idx0 = modeloTabla->index(idx.row(), 0);
        int idLocal = modeloTabla->data(idx0, RoleIdLocal).toInt();
        int idTienda = modeloTabla->data(idx0, RoleIdTienda).toInt();
        int idProv = modeloTabla->data(idx0, RoleIdProveedor).toInt();
        QString nFact = modeloTabla->data(idx0, RoleNumFactura).toString();

        if (actualizarPagoFactura(idTienda, idLocal, nFact, idProv, nuevoEstado)) {
            actualizadas++;
        }
    }

    if (actualizadas > 0) {
        int scrollPos = ui->tableView->verticalScrollBar() ? ui->tableView->verticalScrollBar()->value() : 0;
        llenarTabla();
        if (ui->tableView->verticalScrollBar()) {
            ui->tableView->verticalScrollBar()->setValue(scrollPos);
        }
    } else {
        QMessageBox::warning(this, tr("Error"),
                             tr("No se pudo actualizar el estado de pago de las facturas seleccionadas."));
    }
}

void VerFacturas::on_tableView_doubleClicked(const QModelIndex &index)
{
    on_tableView_clicked(index);
    if (idFactura.isEmpty()) {
        return;
    }

    // Si es log de VeriFactu, mostramos el diálogo de detalles con el XML y los hashes
    if (tipoDocumento == "verifactu_logs") {
        QSqlQuery query(QSqlDatabase::database(conf->getConexionLocal()));
        query.prepare("SELECT hash_actual, hash_anterior, cadena_firmada FROM verifactu_logs WHERE id_factura = :id_factura");
        query.bindValue(":id_factura", idFactura.toInt());

        if (query.exec() && query.next()) {
            QString hashActual = query.value("hash_actual").toString();
            QString hashAnterior = query.value("hash_anterior").toString();
            QString xmlContent = query.value("cadena_firmada").toString();

            QDialog *dial = new QDialog(this);
            dial->setWindowTitle(tr("Detalles de Remisión VeriFactu - Ticket %1").arg(idFactura));
            dial->resize(750, 550);

            QVBoxLayout *layout = new QVBoxLayout(dial);

            QLabel *lblHashes = new QLabel(dial);
            lblHashes->setText(tr("<b>Hash Actual (Huella):</b> <code style='color:#0055ff;'>%1</code><br>"
                                  "<b>Hash Anterior (Encadenamiento):</b> <code>%2</code>")
                               .arg(hashActual, hashAnterior));
            lblHashes->setTextInteractionFlags(Qt::TextSelectableByMouse);
            layout->addWidget(lblHashes);

            QLabel *lblXml = new QLabel(tr("<b>Contenido XML enviado a la AEAT:</b>"), dial);
            layout->addWidget(lblXml);

            QTextEdit *txtXml = new QTextEdit(dial);
            txtXml->setReadOnly(true);
            txtXml->setPlainText(xmlContent);
            txtXml->setFont(QFont("Monospace", 9));
            layout->addWidget(txtXml);

            QDialogButtonBox *btnBox = new QDialogButtonBox(QDialogButtonBox::Close, dial);
            connect(btnBox, &QDialogButtonBox::rejected, dial, &QDialog::close);
            layout->addWidget(btnBox);

            dial->exec();
            delete dial;
        } else {
            QMessageBox::warning(this, tr("Advertencia"),
                                 tr("No se encontraron registros de VeriFactu en la base de datos para el ticket %1.").arg(idFactura));
        }
        return;
    }

    QString origenImpresion = conf->getConexionLocal();
    if (esModoNube()) {
        int idTienda = modeloTabla->data(modeloTabla->index(index.row(), 0), RoleIdTienda).toInt();
        QString nombreTienda = m_nombresTiendas.value(idTienda, tr("Tienda %1").arg(idTienda));
        origenImpresion = QString("NUBE:%1:%2").arg(idTienda).arg(nombreTienda);
    }

    // Generar e imprimir documento respetando si es factura o albarán
    imprimirFacturaProveedor factura(origenImpresion, datos, idFactura, tipoDocumento);
}

void VerFacturas::on_tableView_clicked(const QModelIndex &index)
{
    if (!modeloTabla || !index.isValid()) {
        return;
    }

    QModelIndex indice = modeloTabla->index(index.row(), 0);
    idFactura = modeloTabla->data(indice, Qt::EditRole).toString();
    datos.clear();

    // Conservar las 9 columnas base que esperan imprimirFacturaProveedor y los diálogos de edición
    int maxCols = qMin(modeloTabla->columnCount(), (tipoDocumento == "facturas") ? 9 : 8);
    for (int i = 0; i < maxCols; i++) {
        indice = modeloTabla->index(index.row(), i);
        datos << modeloTabla->data(indice, Qt::EditRole).toString();
    }

    actualizarTextoBotonPagar();
}

void VerFacturas::on_pushButtonVerFactura_clicked()
{
    QModelIndex currentIdx = ui->tableView->currentIndex();
    if ((idFactura.isEmpty() || datos.isEmpty()) && currentIdx.isValid()) {
        on_tableView_clicked(currentIdx);
    }

    if (idFactura.isEmpty() || tipoDocumento == "verifactu_logs") {
        return;
    }

    QString origenImpresion = conf->getConexionLocal();
    if (esModoNube() && currentIdx.isValid()) {
        int idTienda = modeloTabla->data(modeloTabla->index(currentIdx.row(), 0), RoleIdTienda).toInt();
        QString nombreTienda = m_nombresTiendas.value(idTienda, tr("Tienda %1").arg(idTienda));
        origenImpresion = QString("NUBE:%1:%2").arg(idTienda).arg(nombreTienda);
    }

    imprimirFacturaProveedor factura(origenImpresion, datos, idFactura, tipoDocumento);
}

/**
 * @brief Permite a los administradores editar los datos de una factura o albarán (nº, fecha, vencimiento, importes, pagada, notas).
 */
void VerFacturas::on_pushButtonEditar_clicked()
{
    if (!conf || !conf->permisos() || !conf->permisos()->tiene("facturas.editar")) {
        QMessageBox::warning(this, tr("Acceso denegado"),
                             tr("No tiene permiso para editar los datos de una factura o albarán."));
        return;
    }

    if (!modeloTabla || tipoDocumento == "verifactu_logs") {
        return;
    }

    QModelIndex indiceActual = ui->tableView->currentIndex();
    if (!indiceActual.isValid() && ui->tableView->selectionModel() &&
        !ui->tableView->selectionModel()->selectedRows().isEmpty()) {
        indiceActual = ui->tableView->selectionModel()->selectedRows().first();
    }
    if (!indiceActual.isValid()) {
        QMessageBox::information(this, tr("Aviso"),
                                 tr("Seleccione una factura o albarán de la tabla primero."));
        return;
    }

    on_tableView_clicked(indiceActual);

    QModelIndex idx0 = modeloTabla->index(indiceActual.row(), 0);
    int idLocal = modeloTabla->data(idx0, RoleIdLocal).toInt();
    int idTienda = modeloTabla->data(idx0, RoleIdTienda).toInt();
    int idProv = modeloTabla->data(idx0, RoleIdProveedor).toInt();
    QString nFact = modeloTabla->data(idx0, RoleNumFactura).toString();
    QString nombreProveedorActual = (datos.size() > 2) ? datos.at(2) : "";

    bool modoNube = esModoNube();
    QSqlDatabase db = QSqlDatabase::database(conexionActiva());
    QSqlQuery q(db);

    bool esFactura = (tipoDocumento == "facturas");
    QString tabla = modoNube
                        ? (esFactura ? "facturas_nube" : "albaranes_nube")
                        : (esFactura ? "facturas" : "albaranes");
    QString colId = modoNube ? "id_local" : "id";

    QString sql = QString("SELECT totalBase, totalIva, totalRe, total, notas, "
                          "DATE_FORMAT(fechaFactura, '%Y-%m-%d') AS fecha_str%1 "
                          "FROM %2 WHERE %3 = ?%4")
                      .arg(esFactura ? ", DATE_FORMAT(vencimiento, '%Y-%m-%d') AS vencimiento_str, pagada" : "",
                           tabla, colId, modoNube ? " AND id_tienda = ?" : "");
    q.prepare(sql);
    q.bindValue(0, idLocal);
    if (modoNube) {
        q.bindValue(1, idTienda);
    }

    if (!q.exec() || !q.next()) {
        QMessageBox::warning(this, tr("Error"),
                             tr("No se pudo obtener la información del documento '%1'.").arg(nFact));
        return;
    }

    double totalBase = q.value("totalBase").toDouble();
    double totalIva = q.value("totalIva").toDouble();
    double totalRe = q.value("totalRe").toDouble();
    double total = q.value("total").toDouble();
    QString fechaStr = q.value("fecha_str").toString();
    QString vencimientoStr = esFactura ? q.value("vencimiento_str").toString() : QString();
    int pagada = esFactura ? q.value("pagada").toInt() : 0;
    QString notas = q.value("notas").toString();

    DialogConvertirDocumento dialog(
        esFactura ? DialogConvertirDocumento::EditarFactura : DialogConvertirDocumento::EditarAlbaran,
        nFact, nombreProveedorActual, QString::number(idProv),
        totalBase, totalIva, totalRe, total,
        fechaStr, vencimientoStr, pagada, notas, this);

    if (dialog.exec() == QDialog::Accepted) {
        bool esTemporal = false;
        QString connTienda = abrirConexionTienda(idTienda, esTemporal);
        if (connTienda.isEmpty()) {
            QString nombreT = m_nombresTiendas.value(idTienda, tr("Tienda %1").arg(idTienda));
            QMessageBox::critical(this, tr("Sin conexión con tienda"),
                                  tr("No se pudo conectar con la base de datos de '%1' para guardar los cambios.").arg(nombreT));
            return;
        }

        bool ok = base->editarDocumentoCompra(
            connTienda, esFactura, idLocal, nFact, QString::number(idProv),
            dialog.getNuevoNDoc(), dialog.getNuevaFecha(), dialog.getNuevoVencimiento(),
            dialog.getNuevoTotalBase(), dialog.getNuevoTotalIva(), dialog.getNuevoTotalRe(),
            dialog.getNuevoTotal(), dialog.getPagada(), dialog.getNuevasNotas(), idTienda);

        cerrarConexionTienda(connTienda, esTemporal);

        if (ok) {
            int scrollPos = ui->tableView->verticalScrollBar() ? ui->tableView->verticalScrollBar()->value() : 0;
            llenarTabla();
            if (ui->tableView->verticalScrollBar()) {
                ui->tableView->verticalScrollBar()->setValue(scrollPos);
            }
        } else {
            QMessageBox::critical(this, tr("Error"),
                                  tr("No se pudieron guardar los cambios. Compruebe que no exista otro documento con el mismo número para ese proveedor."));
        }
    }
}

/**
 * @brief Permite a los administradores modificar el proveedor asignado al documento/factura seleccionado.
 */
void VerFacturas::on_pushButtonCambiarProveedor_clicked()
{
    // Restricción controlada mediante el permiso granular facturas.editar (solo rol 0 por defecto)
    if (!conf || !conf->permisos() || !conf->permisos()->tiene("facturas.editar")) {
        QMessageBox::warning(this, tr("Acceso denegado"),
                             tr("No tiene permiso para cambiar el proveedor de una factura o documento."));
        return;
    }

    QModelIndex indiceActual = ui->tableView->currentIndex();
    if (!indiceActual.isValid() && ui->tableView->selectionModel() &&
        !ui->tableView->selectionModel()->selectedRows().isEmpty()) {
        indiceActual = ui->tableView->selectionModel()->selectedRows().first();
    }

    if (!indiceActual.isValid() || tipoDocumento == "verifactu_logs") {
        QMessageBox::information(this, tr("Aviso"),
                                 tr("Seleccione un documento o factura de la tabla primero."));
        return;
    }

    on_tableView_clicked(indiceActual);

    QModelIndex idx0 = modeloTabla->index(indiceActual.row(), 0);
    int idTienda = modeloTabla->data(idx0, RoleIdTienda).toInt();
    int idProvViejo = modeloTabla->data(idx0, RoleIdProveedor).toInt();
    QString nombreProveedorActual = (datos.size() > 2) ? datos.at(2) : "";
    QString idProveedorViejo = (idProvViejo > 0)
                                   ? QString::number(idProvViejo)
                                   : base->idProveedor(nombreProveedorActual, conexionActiva());

    DialogCambiarProveedor dialog(idFactura, nombreProveedorActual, this);
    if (dialog.exec() == QDialog::Accepted) {
        QString idNuevo = dialog.getIdProveedorNuevo();
        QString nombreNuevo = dialog.getNombreProveedorNuevo();

        bool esTemporal = false;
        QString connTienda = abrirConexionTienda(idTienda, esTemporal);
        if (connTienda.isEmpty()) {
            QString nombreT = m_nombresTiendas.value(idTienda, tr("Tienda %1").arg(idTienda));
            QMessageBox::critical(this, tr("Sin conexión con tienda"),
                                  tr("No se pudo conectar con la base de datos de '%1' para cambiar el proveedor.").arg(nombreT));
            return;
        }

        bool ok = base->cambiarProveedorFactura(connTienda, idFactura, idProveedorViejo, idNuevo, idTienda);
        cerrarConexionTienda(connTienda, esTemporal);

        if (ok) {
            QMessageBox::information(this, tr("Proveedor actualizado"),
                                     tr("Se ha actualizado el proveedor del documento '%1' a '%2' correctamente.")
                                         .arg(idFactura, nombreNuevo));
            idFactura = "";
            datos.clear();
            llenarTabla();
        } else {
            QMessageBox::critical(this, tr("Error"),
                                  tr("No se pudo actualizar el proveedor en la base de datos."));
        }
    }
}

/**
 * @brief Permite convertir una factura en albarán o un albarán en factura (reclasificación 1 a 1).
 */
void VerFacturas::on_pushButtonConvertir_clicked()
{
    // Restricción controlada mediante el permiso granular facturas.editar (solo rol 0 por defecto)
    if (!conf || !conf->permisos() || !conf->permisos()->tiene("facturas.editar")) {
        QMessageBox::warning(this, tr("Acceso denegado"),
                             tr("No tiene permiso para convertir tipos de documento."));
        return;
    }

    QModelIndex indiceActual = ui->tableView->currentIndex();
    if (!indiceActual.isValid() && ui->tableView->selectionModel() &&
        !ui->tableView->selectionModel()->selectedRows().isEmpty()) {
        indiceActual = ui->tableView->selectionModel()->selectedRows().first();
    }

    if (!indiceActual.isValid() || tipoDocumento == "verifactu_logs") {
        QMessageBox::information(this, tr("Aviso"),
                                 tr("Seleccione un documento de la tabla primero."));
        return;
    }

    on_tableView_clicked(indiceActual);

    QModelIndex idx0 = modeloTabla->index(indiceActual.row(), 0);
    int idLocal = modeloTabla->data(idx0, RoleIdLocal).toInt();
    int idTienda = modeloTabla->data(idx0, RoleIdTienda).toInt();
    int idProvInt = modeloTabla->data(idx0, RoleIdProveedor).toInt();
    QString nombreProveedorActual = (datos.size() > 2) ? datos.at(2) : "";
    QString idProv = (idProvInt > 0)
                         ? QString::number(idProvInt)
                         : base->idProveedor(nombreProveedorActual, conexionActiva());

    bool modoNube = esModoNube();
    QSqlDatabase db = QSqlDatabase::database(conexionActiva());
    QSqlQuery q(db);

    if (tipoDocumento == "facturas") {
        // Conversión: FACTURA -> ALBARÁN
        QString sql = QString("SELECT *, DATE_FORMAT(fechaFactura, '%Y-%m-%d') AS fecha_str, "
                              "DATE_FORMAT(vencimiento, '%Y-%m-%d') AS vencimiento_str "
                              "FROM %1 WHERE %2 = ?%3")
                          .arg(modoNube ? "facturas_nube" : "facturas",
                               modoNube ? "id_local" : "id",
                               modoNube ? " AND id_tienda = ?" : "");
        q.prepare(sql);
        q.bindValue(0, idLocal);
        if (modoNube) {
            q.bindValue(1, idTienda);
        }
        if (!q.exec() || !q.next()) {
            QMessageBox::warning(this, tr("Error"),
                                 tr("No se pudo obtener la información de la factura '%1' en la base de datos.").arg(idFactura));
            return;
        }

        double totalBase = q.value("totalBase").toDouble();
        double totalIva = q.value("totalIva").toDouble();
        double totalRe = q.value("totalRe").toDouble();
        double total = q.value("total").toDouble();
        QString fechaStr = q.value("fecha_str").toString();
        QString vencimientoStr = q.value("vencimiento_str").toString();
        int pagada = q.value("pagada").toInt();
        QString notas = q.value("notas").toString();

        DialogConvertirDocumento dialog(DialogConvertirDocumento::FacturaAAlbaran,
                                        idFactura, nombreProveedorActual, idProv,
                                        totalBase, totalIva, totalRe, total,
                                        fechaStr, vencimientoStr, pagada, notas, this);

        if (dialog.exec() == QDialog::Accepted) {
            QString nuevoNDoc = dialog.getNuevoNDoc();
            QString nuevaFecha = dialog.getNuevaFecha();
            QString nuevasNotas = dialog.getNuevasNotas();

            bool esTemporal = false;
            QString connTienda = abrirConexionTienda(idTienda, esTemporal);
            if (connTienda.isEmpty()) {
                QString nombreT = m_nombresTiendas.value(idTienda, tr("Tienda %1").arg(idTienda));
                QMessageBox::critical(this, tr("Sin conexión con tienda"),
                                      tr("No se pudo conectar con la base de datos de '%1' para realizar la conversión.").arg(nombreT));
                return;
            }

            bool ok = base->convertirFacturaAAlbaran(connTienda, idFactura, idProv,
                                                     nuevoNDoc, nuevaFecha, nuevasNotas, idTienda);
            cerrarConexionTienda(connTienda, esTemporal);

            if (ok) {
                QMessageBox::information(this, tr("Operación exitosa"),
                                         tr("La factura '%1' se ha convertido en el albarán '%2' correctamente.")
                                             .arg(idFactura, nuevoNDoc));

                if (!modoNube && SyncManager::instance()) {
                    SyncManager::instance()->sincronizar();
                }

                idFactura = "";
                datos.clear();
                llenarTabla();
            } else {
                QMessageBox::critical(this, tr("Error"),
                                      tr("No se pudo convertir la factura en albarán. Verifique que no exista ya un albarán con ese número para este proveedor."));
            }
        }
    } else {
        // Conversión: ALBARÁN -> FACTURA
        QString sql = QString("SELECT *, DATE_FORMAT(fechaFactura, '%Y-%m-%d') AS fecha_str "
                              "FROM %1 WHERE %2 = ?%3")
                          .arg(modoNube ? "albaranes_nube" : "albaranes",
                               modoNube ? "id_local" : "id",
                               modoNube ? " AND id_tienda = ?" : "");
        q.prepare(sql);
        q.bindValue(0, idLocal);
        if (modoNube) {
            q.bindValue(1, idTienda);
        }
        if (!q.exec() || !q.next()) {
            QMessageBox::warning(this, tr("Error"),
                                 tr("No se pudo obtener la información del albarán '%1' en la base de datos.").arg(idFactura));
            return;
        }

        double totalBase = q.value("totalBase").toDouble();
        double totalIva = q.value("totalIva").toDouble();
        double totalRe = q.value("totalRe").toDouble();
        double total = q.value("total").toDouble();
        QString fechaStr = q.value("fecha_str").toString();
        QString idFacturaAsociada = q.value("idFactura").toString();
        QString notas = q.value("notas").toString();

        if (!idFacturaAsociada.isEmpty() && idFacturaAsociada != "0") {
            QMessageBox::StandardButton resp = QMessageBox::question(
                this, tr("Albarán agrupado"),
                tr("Este albarán ya figura asignado a la factura '%1'.\n"
                   "¿Desea desvincularlo y convertirlo en una factura independiente?")
                    .arg(idFacturaAsociada),
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
            if (resp != QMessageBox::Yes) {
                return;
            }
        }

        DialogConvertirDocumento dialog(DialogConvertirDocumento::AlbaranAFactura,
                                        idFactura, nombreProveedorActual, idProv,
                                        totalBase, totalIva, totalRe, total,
                                        fechaStr, "", 0, notas, this);

        if (dialog.exec() == QDialog::Accepted) {
            QString nuevoNDoc = dialog.getNuevoNDoc();
            QString nuevaFecha = dialog.getNuevaFecha();
            QString nuevoVencimiento = dialog.getNuevoVencimiento();
            int pagada = dialog.getPagada();
            QString nuevasNotas = dialog.getNuevasNotas();

            bool esTemporal = false;
            QString connTienda = abrirConexionTienda(idTienda, esTemporal);
            if (connTienda.isEmpty()) {
                QString nombreT = m_nombresTiendas.value(idTienda, tr("Tienda %1").arg(idTienda));
                QMessageBox::critical(this, tr("Sin conexión con tienda"),
                                      tr("No se pudo conectar con la base de datos de '%1' para realizar la conversión.").arg(nombreT));
                return;
            }

            bool ok = base->convertirAlbaranAFactura(connTienda, idFactura, idProv,
                                                     nuevoNDoc, nuevaFecha, nuevoVencimiento,
                                                     pagada, nuevasNotas, idTienda);
            cerrarConexionTienda(connTienda, esTemporal);

            if (ok) {
                QMessageBox::information(this, tr("Operación exitosa"),
                                         tr("El albarán '%1' se ha convertido en la factura '%2' correctamente.")
                                             .arg(idFactura, nuevoNDoc));

                if (!modoNube && SyncManager::instance()) {
                    SyncManager::instance()->sincronizar();
                }

                idFactura = "";
                datos.clear();
                llenarTabla();
            } else {
                QMessageBox::critical(this, tr("Error"),
                                      tr("No se pudo convertir el albarán en factura. Verifique que no exista ya una factura con ese número para este proveedor."));
            }
        }
    }
}

void VerFacturas::on_pushButtonCerrar_clicked()
{
    close();
}

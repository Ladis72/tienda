#ifndef VERFACTURAS_H
#define VERFACTURAS_H

#include <QDate>
#include <QDialog>
#include <QMap>
#include <QStandardItemModel>

#include "base_datos.h"
#include "configuracion.h"
#include "visorfacturas.h"

extern Configuracion *conf;

namespace Ui {
class VerFacturas;
}

class VerFacturas : public QDialog
{
    Q_OBJECT

public:
    explicit VerFacturas(QString docType, QWidget *parent = 0);
    ~VerFacturas();

private slots:
    void on_checkBoxTodosProveedores_clicked(bool checked);
    void on_checkBoxTodasFechas_toggled(bool checked);

    void on_pushButtonVer_clicked();
    void on_pushButtonVerPendientes_clicked();

    void on_tableView_doubleClicked(const QModelIndex &index);
    void on_tableView_clicked(const QModelIndex &index);

    void on_pushButtonVerFactura_clicked();
    void on_pushButtonPagar_clicked();
    void on_pushButtonEditar_clicked();
    void on_pushButtonCambiarProveedor_clicked();
    void on_pushButtonConvertir_clicked();
    void on_pushButtonCerrar_clicked();

    void on_comboBoxOrigen_currentIndexChanged(int index);
    void on_comboBoxEstadoPago_currentIndexChanged(int index);
    void on_comboBoxTipoFecha_currentIndexChanged(int index);
    void actualizarTextoBotonPagar();

private:
    void inicializarOrigenes();
    void aplicarPermisos();
    void configurarFiltrosEstado();
    void llenarProveedores();
    void llenarTabla();
    bool esModoNube() const;
    int idTiendaSeleccionada() const;
    QString conexionActiva() const;
    QString abrirConexionTienda(int idTienda, bool &esTemporal);
    void cerrarConexionTienda(const QString &conn, bool esTemporal);
    bool actualizarPagoFactura(int idTienda, int idLocal, const QString &nFact, int idProv, int nuevoEstadoPago);

    Ui::VerFacturas *ui;
    baseDatos *base;
    QString idProveedor, fechaInicial, fechaFinal, idFactura;
    QStandardItemModel *modeloTabla;
    QString tipoDocumento;
    QStringList datos;
    QMap<int, QString> m_nombresTiendas;
    bool m_inicializando;
};

#endif // VERFACTURAS_H

#ifndef TPV_H
#define TPV_H

#include <QCloseEvent>
#include <QHash>
#include <QKeyEvent>
#include <QLabel>
#include <QMessageBox>
#include <QString>
#include <QStandardItemModel>
#include <QWidget>
#include <QCloseEvent>
#include "ClickableLabel.h"
#include "base_datos.h"
#include "buscarproducto.h"
#include "clientes.h"
#include "configuracion.h"
#include "formateo.h"
#include "syncmanager.h"  // para SyncManager::CONEXION_NUBE
#include "totalizar.h"
#include "visorimagenes.h"
#include "monitorcaducidades.h"
#include "motorpromociones.h"
#include "verifactuclass.h"
#include "woocommerceclient.h"
extern Configuracion *conf;

namespace Ui {
class Tpv;

}

class Tpv : public QWidget
{
    Q_OBJECT

public:
    explicit Tpv(QWidget *parent = nullptr);
    ~Tpv();
    void permisos();

    // Carga un encargo en el ticket actual
    bool cargarEncargo(QString codArticulo, double anticipo, int cantidad);
    bool cargarEncargoConId(QString codArticulo, double anticipo, int cantidad, int idEncargo);

    /// @brief Carga un pedido online de WooCommerce en el TPV (con control anti-duplicados).
    bool cargarPedidoOnline(const PedidoOnlineParaTpv &pedido);

private slots:
    void on_btn_cerrar_clicked();
    void on_lineEdit_cod_returnPressed();

    void on_btn_anadir_clicked();

    void on_btn_borrar_clicked();

    void on_lineEdit_desc_returnPressed();

    void on_btn_buscar_notas_clicked();

    void on_btn_cobrar_clicked();

    void on_tableViewTicketsPendientes_clicked(const QModelIndex &index);

    void on_pushButtonBorrarTodo_clicked();

    void on_btn_modificar_clicked();

    void on_lineEdit_cod_cliente_editingFinished();

    void on_lineEdit_nobre_cliente_returnPressed();
    void on_btn_buscar_cliente_avanzado_clicked();

    void on_lineEdit_precio_returnPressed();

    void on_tableView_doubleClicked(const QModelIndex &index);

    void on_tableView_clicked(const QModelIndex &index);

    void on_btn_preTicket_clicked();

    void on_btn_encargo_clicked();
    
    void on_btnGestorEncargos_clicked();

    void usarVale(const QString &serie, int idVale, double cantVale);

    void mostrarFoto();

private:
    int ticket;
    int ticketActual;
    int usuario;
    int cliente;
    int idVale;
    double descuentoCliente, vale;
    // listaConexionesRemotas eliminada: la propagación de vales se hace via nube
    QString conexionLocal, tabla;
    Formateo classFormatear;
    Ui::Tpv *ui;
    QSqlDatabase db;
    baseDatos base;
    QSqlQuery consulta;
    BuscarProducto *buscar;
    totalizar *totalizacion;
    QSqlTableModel *modeloTicket;
    QStandardItemModel *modeloTicketPendiente;
    Clientes *clien;
    VisorImagenes *visor;
    QString currentFotoPath;
    int idEncargoPendiente;
    bool m_recalculandoPromos = false;
    QHash<int, PedidoOnlineParaTpv> m_pedidosWebPorTicketTmp;
    WooCommerceClient *m_wcClient = nullptr;
    
protected:
    void keyPressEvent(QKeyEvent *e) override;
    void closeEvent(QCloseEvent *event) override;
    bool llenar_usuarios(QSqlDatabase db);
    double calcularPrecioTotal();
    double redondear(double num, int dec);
    void calcularNumProductos();
    bool actualizarLineaTicket(QList<QString> lista);
    void recuperarTicketsPendientes();
    void actualizarParrillaVentas();
    void cambiarTicket(int i);
    void ticketNuevo(int ticketnuevo);
    int ticketActualizado();
    QStringList recopilarDatosTicket();
    QStringList recopilarBasesIvas();
    QList<verifactuClass::DesgloseIva> recopilarDesglosesIva();
    QString formatearCadena(QString cadena, int tamano);
    void datosProducto(QString IdProducto);
    void aplicarPromocionesTicketActual();
    void abrirBusquedaAvanzadaClientes(const QString &filtroInicial = QString());
    QString generarDatosFactura(const QStringList datos, const QString ultimoHash);

    QString generarHashFactura(const QString &datosFactura);

    bool grabarLineasTicket(const QString serie,
                            const QMap<int, QPair<QString, QString>> &fechasDevolucion = {},
                            bool descontarStock = true);
    //void mostrarFoto();

signals:
    void cerrar_tpv();
    void pedidoOnlineFacturado(int wcOrderId, const QString &nTicket);
};

#endif // TPV_H

#ifndef TIENDA_H
#define TIENDA_H

#include <QMainWindow>
#include <QResizeEvent>
#include <QPixmap>
#include <QLabel>
#include <QPushButton>
#include <QPalette>
#include <QTimer>


#include "articulos.h"
#include "base_datos.h"

#include "caducidades.h"
#include "cajas.h"
#include "clientes.h"
#include "conexionesremotas.h"
#include "configbase.h"
#include "configlocal.h"
#include "configticket.h"
#include "configuracion.h"
#include "configuracionotros.h"
#include "directorios.h"
#include "entradamercancia.h"
#include "entradasalida.h"
#include "etiquetas.h"
#include "fabricantes.h"
#include "familias.h"
#include "formaspago.h"
#include "formatos.h"
#include "generarvales.h"
#include "gestionpedidos.h"
#include "historicotickets.h"
#include "impuestos.h"
#include "listadoarqueos.h"
#include "listadocaducados.h"
#include "listadosalidas.h"
#include "listadoventaarticulos.h"
#include "listadoventas.h"
#include "proveedores.h"
#include "estadisticas.h"
#include "dialogestadisticasafluencia.h"
#include "dialogestadisticastiendas.h"
#include "dialogestadisticasproductos.h"
#include "dialogestadisticasstockmuerto.h"
#include "dialogestadisticasclientes.h"
#include "dialogestadisticasmermas.h"
#include "salidas.h"
#include "tabwidget.h"
#include "tiendas.h"
#include "tiposentradassalidas.h"
#include "tpv.h"
#include "verfacturas.h"
#include "visorlog.h"
#include "notaswidget.h"
#include "syncmanager.h"
#include "monitorcaducidades.h"
#include "dialogrecomendaciones.h"
#include "verificadorbasedatos.h"
#include "dialogasistenteia.h"
#include "dialogconfigwoocommerce.h"
#include "dialogpromociones.h"
#include "dialogetiquetascatalogo.h"
#include "dialogwoocommerce.h"
#include "woocommerceclient.h"
#include <QSet>
#include <QTimer>
#include "prepararpedidos.h"

extern Configuracion *conf;
class DialogInventario;
namespace Ui {
class Tienda;
}

class Tienda : public QMainWindow
{
    Q_OBJECT

public:
    explicit Tienda(QWidget *parent = nullptr);
    ~Tienda();

    QStringList listaConexiones, conexionesActivas;
    QString conexionMaster;

private slots:
    void on_ventasButton_clicked();
    void permisos(int i);
    //public slots:
    void activar_btn_tpv();

    void on_pushButtonUsuarios_clicked();
    void on_pushButtonArticulos_clicked();
    void on_pushButtonCatalogadorIA_clicked();
    void on_pushButtonFotosMasivo_clicked();
    void on_pushButtonSyncImagenes_clicked();
    void on_pushButtonFamilias_clicked();
    void on_pushButtonFabricantes_clicked();
    void on_pushButtonFormasPago_clicked();
    void on_pushButtonClientes_clicked();
    void on_pushButtonProveedores_clicked();
    void on_pushButtonGestionar_clicked();
    void on_pushButtonPreparar_clicked();
    void on_cajasButton_clicked();
    void on_pushButtonEntradaSalida_clicked();
    void on_movimientosButton_clicked();
    void on_pushButtonPromociones_clicked();
    void on_pushButtonEstadisticas_clicked();
    void on_pushButtonEstadisticasInventario_clicked();
    void on_pushButtonTickets_clicked();
    void on_pushButtonFacturas_clicked();
    void on_listadoVentasButton_clicked();
    void on_pushButtonEntradas_clicked();
    void on_pushButtonCaducidades_clicked();
    void on_pushButtonSalidas_clicked();
    void on_pushButtonEtiquetas_clicked();
    void on_pushButtonEtiquetasCatalogo_clicked();

    void on_pushButtonTicket_clicked();
    void on_pushButtonConfigDB_clicked();
    void on_pushButtonConfigLocal_clicked();
    void on_pushButtonConfiguracion_clicked();
    void on_pushButtonConfigWooCommerce_clicked();
    void on_pushButtonAlbaranes_clicked();
    void on_pushButtonFacturar_clicked();
    void on_pushButtonListadoMovimientos_clicked();
    void on_pushButtonListadoArqueos_clicked();
    void on_pushButtonCaducados_2_clicked();


    void on_pushButtonFormatos_clicked();

    void on_pushButtonInformes_clicked();

    void on_pushButtonTiendas_clicked();

    void refrescarConexiones();

    void on_pushButtonConectar_clicked();

    void onToggleNotas();
    void actualizarNotificacionNotas(int count);



    void on_pushButtonGenerarVales_clicked();
    void on_pushButtonTiendaOnline_clicked();
    // sincronizarVales y comprobarVales eliminados: la propagación de vales
    // se hace ahora vía nube por SyncManager
    void on_pushButtonCopia_clicked();

    void on_pushButtonSesion_clicked();
    void login();

    void on_pushButtonImpuestos_clicked();

    void on_pushButtonVentaArticulos_clicked();
    void on_pushButtonUnificarGlobal_clicked();

    void on_pushButtonEstadisticasAfluencia_clicked();
    void on_pushButtonEstadisticasTiendas_clicked();
    void on_pushButtonEstadisticasProductos_clicked();
    void on_pushButtonEstadisticasStockMuerto_clicked();
    void on_pushButtonEstadisticasClientes_clicked();
    void on_pushButtonEstadisticasMermas_clicked();

    void onRecomendacionesListas(QList<RecomendacionCaducidad> recomendaciones);
    void onBtnMonitorCaducidadesClicked();
    void onMonitorCaducidadesError(QString msg);
    void onBtnAsistenteIAClicked();
    void comprobarPedidosOnlinePendientes();
    void onBtnNotifPedidosWebClicked();
    void abrirPedidoOnlineEnTpv(const PedidoOnlineParaTpv &pedido);

private:
    // sincroVales eliminado: ya no se usa el mecanismo de vales pendientes marcar
    QPushButton *usuario;
    QPalette paleta;

    baseDatos base;
    Ui::Tienda *ui;
    Tpv *T;
    Ususarios *U;
    Articulos *A;
    Familias *F;
    Fabricantes *Fab;
    FormasPago *FPago;
    Clientes *Cli;
    Proveedores *Prov;
    GestionPedidos *GestPed;
    Cajas *caja;
    TiposEntradasSalidas *TiposEntSal;
    EntradaSalida *ES;
    HistoricoTickets *HT;
    VerFacturas *VFact;
    ListadoVentas *ListVent;
    ListadoVentaArticulos *VentaArticulos;
    EntradaMercancia *Entradas;
    Caducidades *Cad;
    Salidas *Salid;
    Etiquetas *Etiq;

    ConfigTicket *CTicket;
    ConfigBase *CBase;
    ConfigLocal *CLocal;
    ConfiguracionOtros *ConfigOtros;
    ListadoSalidas *ListSalidas;
    ListadoArqueos *ListaArqueos;
    ListadoCaducados *ListaCaducados;
    Formatos *Format;
    Estadisticas *estadisticasDialog;
    DialogEstadisticasAfluencia *estadisticasAfluenciaDialog;
    DialogEstadisticasTiendas *estadisticasTiendasDialog;
    DialogEstadisticasProductos *estadisticasProductosDialog;
    DialogEstadisticasStockMuerto *estadisticasStockMuertoDialog;
    DialogEstadisticasClientes *estadisticasClientesDialog;
    DialogEstadisticasMermas *estadisticasMermasDialog;
    DialogInventario *inventarioDialog;

    // Métodos para cambiar estilos de cabecera
    void setupHeaderStyles();
    Directorios *Director;
    tiendas *Sucursal;
    conexionesRemotas *conexiones;

    GenerarVales *genVales;
    impuestos *editatImpuestos;
    SyncManager *managerSync;
    QLabel *labelEstadoNube;


    void cerrarAplicacion();
    void cerrarVentanasSesion();
    void cargarLogo();
    void limpiarCopiasAntiguas(const QString &directorio);
    NotasWidget *notasWidget;
    QPushButton *btnNotifNotas;
    QPushButton *btnNotifPedidosWeb = nullptr;
    QPushButton *btnEditorPermisos;
    WooCommerceClient *m_wcMonitor = nullptr;
    QTimer *m_timerPedidosWeb = nullptr;
    QSet<int> m_wcPedidosYaAvisados;
    void configurarMonitorPedidosWeb();
    void actualizarBadgePedidosWeb(int pendientes, const QString &tooltip);
    QPushButton *btnVerifactu;
    QPushButton *btnVisorLog;
    QPushButton *btnVerificarBD;
    QPushButton *btnEncargosMain = nullptr;
    QSplitter   *mainSplitter;
    QTimer      *verifactuTimer;
    
    // Monitor Inteligente de Caducidades
    QPushButton *btnMonitorCaducidades;
    MonitorCaducidades *m_monitorCaducidades;
    QList<RecomendacionCaducidad> m_recomendacionesActivas;

    // Asistente Inteligente IA
    QPushButton *btnAsistenteIA;
    DialogAsistenteIA *m_dialogAsistenteIA = nullptr;

    // Panel flotante de Notas para acceso global (Shift+F12)
    void onToggleNotasGlobal();
    QDialog *m_dialogNotasFlotante = nullptr;
    NotasWidget *m_notasWidgetFlotante = nullptr;

protected:
    void resizeEvent(QResizeEvent *event) override;
    void closeEvent(QCloseEvent *event) override;
    bool eventFilter(QObject *obj, QEvent *event) override;
private:
    QPixmap logoOriginal;
};

#endif // TIENDA_H

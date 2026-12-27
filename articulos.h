#ifndef ARTICULOS_H
#define ARTICULOS_H

#include "base_datos.h"
#include "buscarproducto.h"
#include "conexionesremotas.h"
#include "configuracion.h"

#include "ClickableLabel.h"
#include "comprasventasremoto.h"
#include "dialogtrazabilidad.h"
#include "fabricantes.h"
#include "familias.h"
#include "graficoventaswidget.h"
#include "stock.h"
#include "visorfacturas.h"
#include "visorimagenes.h"
#include "woocommerceclient.h"

#include <QAction>
#include <QDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QList>
#include <QTreeWidget>

extern Configuracion *conf;
struct DatosGrafico
{
    QString titulo;
    QStringList categorias;
    QList<QList<double>> series;
    QStringList nombresSeries;
};
namespace Ui {
class Articulos;
}

class Articulos : public QDialog
{
    Q_OBJECT

public:
    explicit Articulos(QWidget *parent = nullptr);
    ~Articulos();
    void borrarFormulario();
    void aplicarPermisos();
    void cargarArticuloPorCodigo(const QString &codigo);

private slots:
    void on_pushButtonAnterior_clicked();

    void on_pushButtonSiguiente_clicked();

    void on_pushButtonModificar_clicked();

    void on_pushButtonBorrar_clicked();

    void on_pushButtonPonerFoto_clicked();

    void on_pushButtonBuscarFotoInternet_clicked();

    void on_pushButtonBorrarFoto_clicked();

    void on_pushButtonRefrescar_clicked();

    void on_lineEditCodFamila_textChanged(const QString &arg1);

    void on_lineEditCodFabricante_textChanged(const QString &arg1);

    void on_lineEditDesc_returnPressed();

    void on_pushButtonBuscarNotas_clicked();
    void on_pushButtonGenerarDescripcionIA_clicked();
    void on_pushButtonCatalogadorLote_clicked();
    void on_pushButtonFotosLote_clicked();

    void on_lineEditCod_returnPressed();

    void on_pushButtonBuscarFamilia_clicked();

    void on_pushButtonBuscarFabricante_clicked();

    void on_pushButtonNuevo_clicked();

    void on_radioButtonVentasDia_clicked();

    void on_radioButtonVentasMes_clicked();

    void on_radioButtonVentasAno_clicked();

    void on_radioButtonFacturas_clicked();

    void on_radioButtonMeses_clicked();

    void on_radioButtonAnos_clicked();
    void on_radioButtonProveedores_clicked();

    void on_pushButtonVer_clicked();

    void on_pushButtonAnadir_clicked();
    
    void on_pushButtonAnadirAPedido_clicked();
    void on_pushButtonAnadirASalidas_clicked();

    void on_pushButtonTrazabilidad_clicked();

    void on_pushButtonEliminar_clicked();

    void on_tableViewCompras_clicked(const QModelIndex &index);

    void on_pushButtonEtiqueta_clicked();
    void on_pushButtonCambiarCodigo_clicked();



    void mostrarFoto();

    void on_pushButtonHistorialPrecios_clicked();

    void on_pushButtonVerFactura_clicked();
    void on_pushButtonCambiarProveedor_clicked();

    void on_checkBoxRemoto_stateChanged(int arg1);

    void on_treeWidgetStockTiendas_itemDoubleClicked(QTreeWidgetItem *item, int column);

    void on_pushButtonPublicarWooCommerce_clicked();

    void on_pushButtonNuevaPromoArt_clicked();
    void on_pushButtonGestionarPromoArt_clicked();
    void on_pushButtonQuitarPromoArt_clicked();
    void on_tableWidgetPromocionesArt_cellDoubleClicked(int row, int column);
    void on_checkBoxEsPack_toggled(bool checked);
    void on_pushButtonAnadirCompPack_clicked();
    void on_pushButtonEditarCantPack_clicked();
    void on_pushButtonQuitarCompPack_clicked();

    void on_pushButtonAgregarEtiquetaArt_clicked();
    void on_pushButtonQuitarEtiquetaArt_clicked();
    void on_pushButtonGestionarEtiquetasArt_clicked();

private:
    Ui::Articulos *ui;

    baseDatos base;
    QSqlQueryModel *modeloTabla = nullptr;
    QSqlQueryModel *modeloVentas = nullptr;
    QSqlQueryModel *modeloCompras = nullptr;
    QSqlTableModel *modeloAux = nullptr;
    QDataWidgetMapper *mapper = nullptr;
    QString nFactura, idProveedor;
    QStringList listaConexionesRemotas;
    bool remoto = false;
    GraficoVentasWidget *graficoVentas = nullptr;
    bool m_modoHtmlDescripcionOnline = false;
    QAction *m_actHtmlDescOnline = nullptr;
    QList<QAction *> m_accionesFormatoDescOnline;
    int m_wcProductIdActual = 0;
    int m_wcMediaIdActual = 0;
    QString m_wcMediaHashActual;
    WooCommerceClient *m_wcClient = nullptr;
    double m_ultimoCosteCompraOnline = -1.0; ///< Último coste unitario con descuentos e IVA (-1 si no hay compras)
    QString m_tooltipUltimoCosteOnline;      ///< Desglose detallado del cálculo para mostrar al pasar el ratón
    //Familias *F;
    void cargarDatosGrafico(DatosGrafico nuevosDatos);

    void refrescarBotones(int i);
    QStringList recogerDatosFormulario();
    DatosOnlineArticulo recogerDatosOnlineFormulario() const;
    void cargarDatosOnlineEnFormulario(const DatosOnlineArticulo &online);
    void actualizarPrecioFinalOnline();
    void actualizarUltimoCosteCompraOnline();
    void refrescarEtiquetaUltimoCosteOnline(double precioFinalOnline);
    bool validarFechasOfertaOnline();
    void sincronizarArticuloConWooCommerce(const QString &cod,
                                           const DatosOnlineArticulo &online,
                                           bool silencioso,
                                           bool regenerarFichaCompleta = false);
    void recargarTabla();
    void cargarVentas();
    bool eventFilter(QObject *obj, QEvent *event);
    void keyPressEvent(QKeyEvent *e);
    void cargarCompras();
    void cargarCodAux();
    void cargarPromocionesArticulo();
    void cargarComponentesPack();
    void cargarEtiquetasCatalogoCombo();
    void cargarEtiquetasArticulo();
    void sincronizarTagsArticuloConWoo(const QString &cod);
    void actualizarResumenPack();
    void llenarComboFormatos();
    void llenarStockRemoto(QString ean);
    DatosGrafico extraerVentasPorFechas(QSqlQueryModel *modelo);
    static QStringList crearConexionesRemotas(QSqlQuery consultaRemota);
};

#endif // ARTICULOS_H

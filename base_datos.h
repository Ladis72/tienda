#ifndef BASE_DATOS_H
#define BASE_DATOS_H

#include <QDataWidgetMapper>
#include <QHash>
#include <QMap>
#include <QVector>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QSqlQueryModel>
#include <QSqlRecord>
#include <QSqlTableModel>
#include "configuracion.h"

#include <QDebug>

extern Configuracion *conf;

/**
 * @brief Datos específicos de publicación, precios, ofertas y logística para la tienda online (WooCommerce).
 */
struct DatosOnlineArticulo
{
    bool disponibleOnline = false;
    double descuentoOnline = 0.0;
    double precioOnline = 0.0;          // <= 0.0 indica NULL en BD (usar PVP de tienda)
    QString nombreOnline;               // Vacío indica NULL en BD (usar descripción TPV)
    QString descripcionOnline;          // Vacío indica NULL en BD
    int pesoGramos = 0;
    int stockMinimoOnline = 0;
    QString fechaInicioOferta;          // Formato "yyyy-MM-dd", vacío indica NULL en BD
    QString fechaFinOferta;             // Formato "yyyy-MM-dd", vacío indica NULL en BD
    bool destacadoOnline = false;
    bool soloRecogidaTienda = false;
    bool envioFrio = false;
    bool permitirSinStock = false;
    int wcProductId = 0;                // <= 0 indica NULL en BD
    int wcMediaId = 0;                  // <= 0 indica NULL en BD
    QString wcMediaHash;                // SHA-256 hexadecimal (64 chars) de la última foto subida/enlazada en WooCommerce
};

/**
 * @brief Datos ampliados y de tienda online (WooCommerce) para la tabla `clientes`.
 */
struct DatosOnlineCliente
{
    QString pais = QStringLiteral("ES");
    bool origenWeb = false;
    QString envioNombre;
    QString envioDireccion;
    QString envioCp;
    QString envioLocalidad;
    QString envioProvincia;
    QString envioPais;
    QString envioTelefono;
    int wcCustomerId = 0;               // <= 0 indica NULL en BD
};

/**
 * @brief Línea normalizada de un pedido WooCommerce lista para cargar en el TPV.
 */
struct LineaPedidoOnlineTpv
{
    QString cod;                        // SKU enlazado a articulos/codaux, o "0" para gastos de envío / genéricos
    QString descripcion;
    int cantidad = 1;
    double precioUnitarioConIva = 0.0;
    int iva = 21;
    double totalLinea = 0.0;
};

/**
 * @brief Pedido de WooCommerce preparado para importarse y facturarse en el TPV.
 */
struct PedidoOnlineParaTpv
{
    int wcOrderId = 0;
    QString wcOrderNumber;
    int idCliente = 1;
    QString nombreClienteResumen;
    QString fechaPedido;                // Formato "yyyy-MM-dd"
    double totalWeb = 0.0;
    QString metodoPagoWeb;
    QString envioTexto;                 // Dirección de envío en varias líneas
    QVector<LineaPedidoOnlineTpv> lineas;
};

/**
 * @brief Registro persistido en `wc_pedidos_importados` que enlaza un pedido web con un ticket/factura TPV.
 */
struct DatosPedidoWebTicket
{
    int wcOrderId = 0;
    QString wcOrderNumber;
    QString nticket;
    int idCliente = 1;
    QString fechaPedido;                // Formato "yyyy-MM-dd"
    double totalWeb = 0.0;
    QString metodoPagoWeb;
    QString envioTexto;
    QString estadoWcFinal;
};

class baseDatos
{
public:
    baseDatos();
    bool base_datos_abierta();
    static bool conectar(
        QString host, QString puerto, QString baseDatos, QString usuario, QString clave);
    /// @brief Comprueba y añade si faltan las columnas de tienda online en la tabla `articulos`.
    static void asegurarColumnasOnlineArticulos(QSqlDatabase db);
    /// @brief Comprueba y añade si falta `wc_category_id` e índice en la tabla `familias`.
    static void asegurarColumnasOnlineFamilias(QSqlDatabase db);
    /// @brief Crea de forma idempotente las tablas `etiquetas_catalogo`, `etiqueta_alias`
    /// y `articulo_etiquetas` para etiquetas transversales de catálogo (WooCommerce).
    static void asegurarTablasEtiquetasCatalogo(QSqlDatabase db);
    /// @brief Comprueba si `articulos` y `familias` tienen los enlaces WooCommerce requeridos.
    static QStringList verificarEsquemaCatalogoOnline(QSqlDatabase db);
    /// @brief Migra de forma segura e idempotente tipos de datos (FLOAT/DOUBLE→DECIMAL),
    /// longitudes de descripción (→VARCHAR(255)), default de arqueos.usuario,
    /// claves primarias de albaranes/facturas e índices duplicados.
    /// Agrupa todos los cambios en un único ALTER TABLE por tabla y solo se ejecuta
    /// una vez por base de datos y sesión (salvo si forzar == true).
    static void asegurarTiposDatosYLongitudes(QSqlDatabase db, bool forzar = false);
    /// @brief Comprueba si quedan tipos de datos, longitudes, PK o índices duplicados por migrar.
    /// Devuelve lista de discrepancias (vacía si la base de datos ya está al día).
    static QStringList verificarTiposDatosYLongitudes(QSqlDatabase db);
    /// @brief Extrae de un QSqlRecord los campos de tienda online con valores por defecto seguros.
    static DatosOnlineArticulo extraerDatosOnline(const QSqlRecord &rec);
    /// @brief Calcula el hash SHA-256 hexadecimal (64 caracteres) del contenido de un archivo local.
    static QString calcularSha256Archivo(const QString &rutaArchivo);
    /// @brief Actualiza los identificadores de producto/medio WooCommerce y su hash en la tabla `articulos`.
    static bool actualizarEstadoMediaWoo(QSqlDatabase db, const QString &cod,
                                         int wcProductId, bool actualizarMedia,
                                         int wcMediaId, const QString &wcMediaHash);
    /// @brief Crea de forma idempotente la tabla `wc_pedidos_importados` para control anti-duplicados y factura web.
    static void asegurarTablaPedidosWoo(QSqlDatabase db);
    /// @brief Registra un pedido WooCommerce como importado/facturado en local (y en nube si está disponible).
    static bool registrarPedidoWebImportado(QSqlDatabase dbLocal, const DatosPedidoWebTicket &info);
    /// @brief Comprueba si un pedido WooCommerce ya fue pasado a ticket/factura en local o en nube.
    static bool pedidoWebYaImportado(QSqlDatabase dbLocal, int wcOrderId, QString *nTicketOut = nullptr);
    /// @brief Devuelve el mapa `wc_order_id -> nticket` combinando local y nube.
    static QHash<int, QString> obtenerPedidosWebImportados(QSqlDatabase dbLocal);
    /// @brief Obtiene los metadatos web asociados a un ticket/factura concreto (para la plantilla PDF web).
    static DatosPedidoWebTicket obtenerPedidoWebPorTicket(QSqlDatabase dbLocal, const QString &nTicket);
    /// @brief Amplía de forma idempotente las columnas existentes y añade los campos de tienda online en `clientes`.
    static void asegurarColumnasOnlineClientes(QSqlDatabase db);
    /// @brief Comprueba si el esquema de `clientes` cumple la estructura ampliada para WooCommerce.
    /// Devuelve lista de discrepancias (vacía si coincide al 100%).
    static QStringList verificarEsquemaClientes(QSqlDatabase db);
    /// @brief Extrae de un QSqlRecord los campos ampliados/online de un cliente con valores por defecto seguros.
    static DatosOnlineCliente extraerDatosOnlineCliente(const QSqlRecord &rec);
    bool guardarDatosConexion(
        QString host, QString puerto, QString baseDatos, QString usuario, QString clave);
    bool guardarDatosConexionMaster(
        QString host, QString puerto, QString baseDatos, QString usuario, QString clave);
    QStringList datosConexionMaster();
    QStringList datosConexionLocal();
    QStringList datosConexion();
    QSqlQuery usuarios(QSqlDatabase db);
    QSqlQuery fpago(QSqlDatabase db);
    QSqlDatabase conexion();
    QStringList datosTiendaLocal(QString db);

    //FUNCIONES ARTÍCULOS
    QSqlRecord consulta_producto(QString nombreConnexion, QString cod);
    QSqlQuery buscarProducto(QSqlDatabase db, QString tabla, QString nombre);
    // Búsqueda inteligente de productos basada en el campo notas y descripción
    QSqlQuery buscarPorNotas(QSqlDatabase db, QString texto);
    bool insertarUsuario(QSqlDatabase db, QStringList datos);
    bool modificarUsuaruio(QSqlDatabase db, QStringList datos, QString dato);
    bool modificarFotoUsusario(QString foto, int id);
    bool modificarArticulo(QSqlDatabase db, QStringList datos, QString dato,
                           const DatosOnlineArticulo *datosOnline = nullptr);
    bool insertarArticulo(QSqlDatabase db, QStringList datos,
                          const DatosOnlineArticulo *datosOnline = nullptr);
    bool descontarArticulo(QString db, QString cod, int uds);
    bool actualizarFechaVentaArticulo(QString db, QString cod, QString fecha);
    bool actualizarArticulosDesdeCompras(QString base,QStringList datos);
    bool modificarFotoArticulo(QString foto, QString dato);
    QString resolverRutaImagen(QString nombreFoto);
    bool propagarCambioCodigoArticulo(QString oldCod, QString newCod);
  bool existeArticuloEnNube(QString cod);
  QSqlRecord getArticuloNube(QString cod);
  bool actualizarArticuloDesdeRecord(QString cod, const QSqlRecord &record);

    //FUNCIONES CLIENTES

    QSqlQuery ventasClientes(QString nombreConexion, QDate fechaI, QDate fechaF);
    double valeCliente(QString nombreConexion, QString idCLiente);
    bool caducarVales(QString nombreConexion);
    int idVale(QString nombreConexion, QString idCliente);
    bool usarVale(QString nombreConexion, int idVale);
    // valesPendientesMarcar, hayValesPendientesMarcar, valesPendientes y borrarValePendiente
    // han sido eliminados: la propagaci\u00f3n del estado del vale se hace v\u00eda nube (SyncManager)
    QSqlQuery tickesPorCLiente(QString nombreConexion,
                               QString fechaI,
                               QString fechaF,
                               QString idCliente);
    QSqlQuery productosPorClienteCantidad(QString nombreConexion, QString idCliente, QDate fechaI, QDate fechaF, bool consolidado = false);
    QSqlQuery productosPorClienteFecha(QString nombreConexion, QString idCliente, QDate fechaI, QDate fechaF, bool consolidado = false);

    //FUNCIONES USUARIOS

    bool borrarUsusario(QSqlDatabase db, int dato);
    bool borrarArticulo(QSqlDatabase db, QString dato);
    QString nombreFamilia(QString id);
    QString nombreFabricante(QString id);
    QString nombreUsusario(QString id, QString base);
    QString nombreCliente(QString id);
    QString etiquetaCliente(QString idCliente);
    QString nombreFormaPago(QString id, QString base);
    QString idFormaPago(QString fpago, QString base);

    /**
     * @brief Comprueba si una forma de pago (por ID o por nombre) corresponde a efectivo.
     */
    bool esFormaPagoEfectivo(QString fpago, QString base);

    /**
     * @brief Devuelve la suma acumulada de anticipos de encargos en tarjetas/no-efectivo desde el último arqueo.
     */
    double anticiposNoEfectivoDesdeUltimoArqueo(QString fechaI, QString horaI, QString base);

    /**
     * @brief Devuelve la cantidad de operaciones de anticipos en tarjeta/no-efectivo desde el último arqueo.
     */
    int nAnticiposNoEfectivoDesdeUltimoArqueo(QString fechaI, QString horaI, QString base);

    bool insertarEtiqueta(QString base, QString etiqueta);
    bool modificarTienda(QStringList datos);
    bool borrarTienda(QString dato);
    bool crearTienda(QStringList datos);
    QSqlQuery tiendas(QSqlDatabase db);
    int idTiendaDesdeNombre(QSqlDatabase db, QString nombreTienda);
    //Funciones PROVEEDORES
    QString nombreProveedor(QString id, QString base);
    QString idProveedor(QString nombre, QString base);
    bool modificarProveedor(QSqlDatabase db, QStringList datos, QString dato);
    bool borrarProveedor(QSqlDatabase db, QString dato);
    QString descuentoProveedor(QString proveedor);
    QStringList listadoProveedores(QString db);
    QString codigoParaNuevoProveedor();
    QString codigoDesdeAux(QString base, QString aux);
    //Funciones TICKETS
    QSqlQuery datosTicket(QString base, QString nTicket, bool esSerieB = false);
    QSqlQuery consultarLineasTicket(QString base, QString nTicket, bool esSerieB = false);
    double obtenerNumeroUltimoTicket(QSqlDatabase db);
    /// @brief Obtiene el siguiente número de ticket de forma atómica (FOR UPDATE).
    /// DEBE llamarse dentro de una transacción activa para garantizar exclusión mutua.
    int obtenerSiguienteTicketAtomico(QSqlDatabase db);
    QSqlQuery tcketsPendientes(QSqlDatabase db);
    int maxTicketPendiente(QSqlDatabase db);
    bool nuevoTicketTmp(int orden, int cliente, int vendedor);
    bool actualizarClienteTicketTmp(int orden, int cliente);
    bool grabarTicket(QString base, QString serie, QStringList datos);
    bool grabarLineaTicket(QStringList datos);
    bool borrarTicketTmp(int ticket);
    bool modificarCliente(QSqlDatabase db, QStringList datos, QString dato,
                          const DatosOnlineCliente *datosOnline = nullptr);
    bool borrarCliente(QSqlDatabase db, int idCliente);
    bool crearCliente(QSqlDatabase db, QStringList datos,
                      const DatosOnlineCliente *datosOnline = nullptr);
    double descuentoCliente(QString idCliente);
    bool crearProveedor(QSqlDatabase db, QStringList datos);
    double sumarColumna(QString base,
                        QString tabla,
                        QString campo,
                        QString campoCondicion = NULL,
                        QString condicion = "%%");
    int contarLineas(QString tabla,
                     QString base,
                     QString campoCondicion = NULL,
                     QString condicion = "%%");
    bool insertarES(QStringList datos, QString base, QString usuario);
    QStringList recuperarConfigTicket(QString base);
    bool ticketPromo(QString base);
    bool grabarConfiguracionTicket(QStringList configTicket);
    //Funciones PEDIDOS
    QSqlQuery recuperarPedidos(QString base);
    bool crearPedido(QString proveedor, QString nPedido, QString fecha, QString base);
    bool borrarPedido(QString base, QString numeroPedido);
    bool grabarLineaPedido(QString base, QStringList datos);
    float sumarIvasPedido(QString base, QString idPedido, QString tipoIva);
    float sumarRePedido(QString base, QString idPedido, QString tipoIva);
    float sumarBasesPedido(QString base, QString idPedido, QString tipoIva);
    bool borrarLineaPedido(QString base, QString idLinea);
    bool contabilizarPedido(QString base, QStringList datos);
    bool grabarFactura(QString base, QStringList datos);
    bool grabarAlbaran(QString base, QStringList datos);
    bool borrarAlbaranTmp(QString idAlbaran);
    bool pasarLineaPedidoAHistorico(QString base, QStringList datos);
    bool modificarLineaPedido(QString base, QStringList datos);
    QStringList listadoPrestamistas();
    QStringList datosFactura(QSqlDatabase db, QString nFactura);
    bool cambiarProveedorFactura(QString base, QString nDoc, QString idProveedorViejo, QString idProveedorNuevo, int idTiendaOverride = 0);
    bool convertirFacturaAAlbaran(QString base, const QString &nFactura, const QString &idProveedor, const QString &nuevoNDoc, const QString &fecha, const QString &notas, int idTiendaOverride = 0);
    bool convertirAlbaranAFactura(QString base, const QString &nAlbaran, const QString &idProveedor, const QString &nuevoNDoc, const QString &fecha, const QString &vencimiento, int pagada, const QString &notas, int idTiendaOverride = 0);
    bool editarDocumentoCompra(QString base, bool esFactura, int idLocal, const QString &nDocOriginal,
                               const QString &idProveedor, const QString &nuevoNDoc, const QString &nuevaFecha,
                               const QString &nuevoVencimiento, double totalBase, double totalIva,
                               double totalRe, double total, int pagada, const QString &notas,
                               int idTiendaOverride = 0);
    void reconciliarAlbaranesYFacturas(QString base);

    //Funciones CAJAS
    QSqlQuery ventas(QString fecha, QString tabla, QString base);
    QSqlQuery ventasPorUsusario(QString fecha, QString base);
    QSqlQuery ventasDesdeUltimoArqueo(QString fechaI, QString horaI, QString tabla, QString base);
    QSqlQuery recuperarDatosUltimoArqueo(QString base);
    bool grabarArqueo(QStringList datos, QString base,
                      const QMap<double, int> &desglose = QMap<double, int>());
    QMap<double, int> recuperarDesgloseArqueo(int idArqueo, QString base);
    bool enviarArqueoGoogleSheets(const QStringList &datos, const QMap<double, int> &desglose, QObject *parent = nullptr);
    bool enviarArqueoPorIdGoogleSheets(int idArqueo, QString base, QObject *parent = nullptr);
    QSqlQuery ventasEntreFechas(QString fechaI, QString FechaF, QString tabla, QString base);
    int nTarjetasDesdeUltimoArqueo(QString fechaI, QString horaI, QString base);
    double anticiposEfectivoDesdeUltimoArqueo(QString fechaI, QString horaI, QString base);
    //Funciones GENERALISTAS
    QSqlQuery devolverTablaCompleta(QString base, QString nombreTabla);
    QSqlQuery ejecutarSentencia(QString sentencia, QString base);
    QSqlQuery ejecutarSentencia(QString sentencia, QSqlDatabase db);
    double ESdesdeFecha(QString fecha, QString hora, QString base);
    bool existeDatoEnTabla(QSqlDatabase db, QString tabla, QString columna, QString dato);
    void insertarEnTabla(QSqlDatabase db, QString tabla, QStringList datos);
    void vaciarTabla(QString tabla, QSqlDatabase db);
    QSqlQuery buscarEnTabla(QSqlDatabase db, QString tabla, QString campo, QString dato);

    //Funciones LOTES
    QString idLote(QString base,
                   QString cod,
                   QString lote,
                   QString fecha); //Devuelve el id del lote igual o 0 si no existe
    void aumentarLote(QString base, QString idLote, int uds);
    void disminuirLote(QString cod, QString fecha, int uds);
    void crearLote(QString base, QString ean, QString lote, QString fecha, QString uds);
    int compensarStockNegativo(QString base, QString cod, int udsPositivas);
    QSqlQuery lotesProducto(QString cod, QString nombreConnexion);
    QString sumarStockArticulo(QString id, QString nombreConnexion);
    int unidadesLote(QString base, QString idLote);
    bool borrarLotesArticulo(QString nombreConexion, QString codigo);

    //Funciones LISTADOS
    QString ticketCercanoFecha(QString tabla, QString fecha, QString cuando);
    QSqlQuery estadisticasVentaProductos(QString nPrimerTicket,
                                         QString nUltimoTicket,
                                         QString nPrimerTicketB,
                                         QString nUltimoTicketB);
    QSqlQuery listadoVentaArticulos(QString inicio, QString final, QString nombreDB);
    QSqlQuery listadoMovimientosEfectivo(QString db, QString inicio, QString final, int idTipo = -1);
    QSqlQuery listadoCaducados(QString base, QString desde, QString hasta);

    // Funciones ESTADÍSTICAS.
    // El parámetro 'consolidado' indica si incluir las tablas ticketss y lineasticketss
    // además de tickets y lineasticket (se activa con F2 en el panel de estadísticas).
    QSqlQuery estadisticasVentasPorPeriodo(const QString &db, const QDate &desde, const QDate &hasta, const QString &agrupacion, bool consolidado = false);
    QSqlQuery estadisticasVentasPorUsuario(const QString &db, const QDate &desde, const QDate &hasta, bool consolidado = false);
    QSqlQuery estadisticasVentasPorFormaPago(const QString &db, const QDate &desde, const QDate &hasta, bool consolidado = false);
    QSqlQuery estadisticasVentasPorFamilia(const QString &db, const QDate &desde, const QDate &hasta, bool consolidado = false);
    QSqlQuery estadisticasTopArticulosVendidos(const QString &db, const QDate &desde, const QDate &hasta, int limite, bool consolidado = false);
    QSqlQuery estadisticasTopArticulosRentables(const QString &db, const QDate &desde, const QDate &hasta, int limite, bool consolidado = false);
    QSqlQuery estadisticasArticulosSinMovimiento(const QString &db, int diasSinVenta);
    QSqlQuery estadisticasMejoresClientes(const QString &db, const QDate &desde, const QDate &hasta, int limite, bool consolidado = false);
    double estadisticasTotalVentas(const QString &db, const QDate &desde, const QDate &hasta, bool consolidado = false);
    int estadisticasNumeroTickets(const QString &db, const QDate &desde, const QDate &hasta, bool consolidado = false);
    int estadisticasTotalArticulosStock(const QString &db);
    int estadisticasClientesActivos(const QString &db, const QDate &desde, const QDate &hasta, bool consolidado = false);
    double estadisticasTotalCompras(const QString &db, const QDate &desde, const QDate &hasta);
    int estadisticasNumeroPedidos(const QString &db, const QDate &desde, const QDate &hasta);

    // Obtiene una conexión activa a la nube verificando su estado y reconectando si expiró
    QSqlDatabase obtenerConexionNube();

    // Funciones ESTADÍSTICAS OPTIMIZADAS PARA LA NUBE (SyncManager::CONEXION_NUBE).
    // Si idTienda <= 0 se consulta toda la cadena (Global), si es > 0 se filtra por esa tienda.
    double estadisticasTotalVentasNube(const QDate &desde, const QDate &hasta, int idTienda = -1);
    int estadisticasNumeroTicketsNube(const QDate &desde, const QDate &hasta, int idTienda = -1);
    double estadisticasTotalComprasNube(const QDate &desde, const QDate &hasta, int idTienda = -1);
    int estadisticasClientesActivosNube(const QDate &desde, const QDate &hasta, int idTienda = -1);
    int estadisticasTotalArticulosStockNube(int idTienda = -1);
    QSqlQuery estadisticasVentasPorPeriodoNube(const QDate &desde, const QDate &hasta, const QString &agrupacion, int idTienda = -1);
    QSqlQuery estadisticasTopArticulosVendidosNube(const QDate &desde, const QDate &hasta, int limite = 100, int idTienda = -1);
    QSqlQuery estadisticasTopArticulosRentablesNube(const QDate &desde, const QDate &hasta, int limite = 100, int idTienda = -1);
    QSqlQuery estadisticasMejoresClientesNube(const QDate &desde, const QDate &hasta, int limite = 50, int idTienda = -1);
    QSqlQuery estadisticasVentasPorUsuarioNube(const QDate &desde, const QDate &hasta, int idTienda = -1);
    QSqlQuery estadisticasVentasPorFormaPagoNube(const QDate &desde, const QDate &hasta, int idTienda = -1);
    QSqlQuery estadisticasVentasPorFamiliaNube(const QDate &desde, const QDate &hasta, int idTienda = -1);
    QSqlQuery estadisticasVentasPorHora(const QString &db, const QDate &desde, const QDate &hasta, bool consolidado = false);
    QSqlQuery estadisticasVentasPorHoraNube(const QDate &desde, const QDate &hasta, int idTienda = -1);
    QSqlQuery estadisticasVentasPorDiaSemana(const QString &db, const QDate &desde, const QDate &hasta, bool consolidado = false);
    QSqlQuery estadisticasVentasPorDiaSemanaNube(const QDate &desde, const QDate &hasta, int idTienda = -1);
    QSqlQuery estadisticasMatrizDiaHora(const QString &db, const QDate &desde, const QDate &hasta, bool consolidado = false);
    QSqlQuery estadisticasMatrizDiaHoraNube(const QDate &desde, const QDate &hasta, int idTienda = -1);
    QSqlQuery estadisticasComparativaTiendasNube(const QDate &desde, const QDate &hasta);
    QSqlQuery estadisticasFormasPagoPorTiendaNube(const QDate &desde, const QDate &hasta);
    QSqlQuery estadisticasEvolucionPorTiendaNube(const QDate &desde, const QDate &hasta, const QString &agrupacion = "mes");
    QSqlQuery estadisticasRankingProductosVentasNube(const QDate &desde, const QDate &hasta, int idFamilia = -1, int limite = 100, int idTienda = -1);
    QSqlQuery estadisticasRankingProductosRentablesNube(const QDate &desde, const QDate &hasta, int idFamilia = -1, int limite = 100, int idTienda = -1);
    QSqlQuery estadisticasDesgloseFamiliasNube(const QDate &desde, const QDate &hasta, int idTienda = -1);
    QSqlQuery estadisticasProductosSinVentasNube(const QDate &desde, const QDate &hasta, int idFamilia = -1, int limite = 100, int idTienda = -1);
    QSqlQuery estadisticasStockMuertoNube(int diasSinVentas = 90, int idFamilia = -1, int limite = 100, int idTienda = -1);
    QSqlQuery estadisticasStockNuncaVendidoNube(int idFamilia = -1, int limite = 100, int idTienda = -1);
    QSqlQuery estadisticasInmovilizadoPorFamiliaNube(int diasSinVentas = 90, int idTienda = -1);
    QSqlQuery estadisticasRankingClientesNube(const QDate &desde, const QDate &hasta, bool soloRegistrados = true, int limite = 100, int idTienda = -1);
    QSqlQuery estadisticasRecurrenciaClientesNube(const QDate &desde, const QDate &hasta, int limite = 100, int idTienda = -1);
    QSqlQuery estadisticasClientesEnRiesgoNube(int diasInactividad = 60, int limite = 100, int idTienda = -1);
    QSqlQuery estadisticasClientesPorLocalidadNube(const QDate &desde, const QDate &hasta, int idTienda = -1);
    QSqlQuery estadisticasRankingMermasNube(const QDate &desde, const QDate &hasta, int idFamilia = -1, int tipoMerma = 0, int limite = 100, int idTienda = -1);
    QSqlQuery estadisticasMermasPorMotivoNube(const QDate &desde, const QDate &hasta, int idTienda = -1);
    QSqlQuery estadisticasMermasPorTiendaNube(const QDate &desde, const QDate &hasta);
    QSqlQuery estadisticasMermasPorFamiliaNube(const QDate &desde, const QDate &hasta, int idTienda = -1);
    QSqlQuery listaFamiliasNube();

    //Funciones de configuración
    QMap<QString, QVariant> leerConfiguracion();
    bool GuardarConfiguracion(QMap<QString, QVariant> datos);
    bool guardarDirectorios(QString base, QMap<QString, QString> directorios);
    QMap<QString, QString> cargarDirectorios(QString base);
    QString devolverDirectorio(QString tipo);
    QString nombreConexionMaster();
    QString nombreConexionLocal();
    bool copiaSeguridad(QString base, QString nombre);

    //Funciones Log
    bool insertarLog(const QString db,
                     const QString &categoria,
                     const QString &usuario,
                     const QString &mensaje);
    QSqlQueryModel *consultarLog(const QString db,
                                 const QString &categoria,
                                 const QString &usuario,
                                 const QDateTime &desde,
                                 const QDateTime &hasta);

    //Funciones VERIFACTU
    QString obtenerUltimoHash(const QString db);
    /// @brief Obtiene el último hash VeriFactu con bloqueo FOR UPDATE.
    /// DEBE llamarse dentro de una transacción activa para garantizar exclusión mutua.
    QString obtenerUltimoHashAtomico(QSqlDatabase db);
    /// @brief Obtiene los datos del último registro VeriFactu con bloqueo FOR UPDATE.
    /// Devuelve [hash_actual, id_factura, fecha_hora] o lista vacía si no hay
    /// registros. DEBE llamarse dentro de una transacción activa.
    QStringList obtenerUltimoRegistroVerifactuAtomico(QSqlDatabase db);
    QString registrarTickeckVerifactu(const QString db,
                                      const int ticket,
                                      const QString fecha,
                                      const QString hora,
                                      const QString hashActual,
                                      const QString hashAnterior,
                                      const QString datosFactura,
                                      const int ususario,
                                      const int estadoEnvio = 1);

    // Funciones NOTAS
    bool crearNota(const QString &db, const QString &titulo, const QString &descripcion,
                   const QString &usuario, const QString &fechaLimite, const QString &prioridad);
    bool actualizarEstadoNota(const QString &db, int idNota, const QString &estado);
    bool actualizarPrioridadNota(const QString &db, int idNota, const QString &prioridad);
    bool editarNota(const QString &db, int idNota, const QString &titulo,
                    const QString &descripcion, const QString &fechaLimite, const QString &prioridad);
    bool eliminarNota(const QString &db, int idNota);
    QSqlQueryModel *consultarNotas(const QString &db, const QString &filtroEstado = "");
    int contarNotasPendientes(const QString &db);
    QString getLastError() const { return m_lastError; }

    // Funciones de Consolidación y Subida a la NUBE (nubeCervantes)
    static bool inicializarEsquemaNube();
    static bool crearTablasIA(QSqlDatabase &db);
    static bool subirTicketNube(int idTienda, int nTicket, const QString &fecha, const QString &hora,
                                double total, int fpago, int cliente, int usuario,
                                const QList<QVariantMap> &lineas,
                                double base = 0.0, double iva = 0.0, double descuento = 0.0,
                                int cobrado = 1, double entrega = 0.0, double cambio = 0.0);
    static bool subirArqueoNube(int idTienda, int idLocal, const QString &fecha, const QString &hora,
                                const QString &usuario, double efectivoReal, double vEfectivo,
                                double vTarjeta, double descuadre, double contado, double entradasSalidas);
    static bool subirPedidoNube(int idTienda, int idLocal, const QString &nDoc, int idProv,
                                const QString &fechaPed, const QString &fechaEnt, double total,
                                const QString &estado, const QString &notas,
                                const QList<QVariantMap> &lineas);
    static bool subirLoteTiendaNube(int idTienda, int idLocal, const QString &cod, const QString &lote, const QString &fecha, double cantidad);
    static bool subirStockTiendaNube(int idTienda, const QString &cod, double stock, double min = 0, double max = 0);
    static bool volcarHistoricoLocalANube(int idTienda, const QString &fechaDesde, QString &resumenResultado);

private:
    QString m_lastError;
    QSqlDatabase db;
    QSqlQuery consulta;
    QSqlQueryModel modelo;
    QString cod;
};

#endif // BASE_DATOS_H

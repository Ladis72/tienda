#include "tienda.h"
#include "conexion.h"
#include "editorpermisos.h"
#include "gestorencargosdialog.h"
#include "login.h"
#include "ui_tienda.h"
#include "ui_dialogseleccionartiendas.h"
#include "ui_dialognotasflotante.h"
#include "unificarproveedores.h"
#include "verfacturas.h"
#include "verifactudialog.h"
#include "verifactuclass.h"

#include "facturaralbaranes.h"
#include "gestorpermisos.h"
#include "dialogenriquecimientomasivo.h"
#include "dialogfotosmasivo.h"
#include "dialogsyncimagenes.h"
#include "dialoginventario.h"
#include <QDebug>
#include <QEvent>
#include <QFileDialog>
#include <QMessageBox>
#include <QThreadPool>
#include <QtConcurrent>
#include <QPalette>
#include <QSettings>
#include <QSizePolicy>
#include <QSplitter>
#include <QDialog>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QListWidget>
#include <QDialogButtonBox>
#include <QPushButton>
#include <QLabel>
#include <QApplication>
#include <QCheckBox>
#include <QShortcut>
#include <QKeyEvent>

/******************************************************************************
 * CONSTRUCTOR principal de la aplicación Tienda
 * Inicializa:
 *  - Conexión a base de datos
 *  - Creación de tablas si no existen
 *  - Widgets principales (splitter, notas, sync)
 *  - Sistema de permisos
 *  - Carga de logo y configuración
 ******************************************************************************/
Tienda::Tienda(QWidget *parent) : QMainWindow(parent), ui(new Ui::Tienda) {

  ui->setupUi(this);

  // Instalar filtro de eventos global para capturar F12, Shift+F12 y F8 desde cualquier ventana/modal
  qApp->installEventFilter(this);

  ui->ventasButton->setToolTip(tr("Abrir TPV de Ventas (F8)"));

  // Inicializar todos los punteros a nullptr para evitar punteros colgantes
  T = nullptr;
  U = nullptr;
  A = nullptr;
  F = nullptr;
  Fab = nullptr;
  FPago = nullptr;
  Cli = nullptr;
  Prov = nullptr;
  GestPed = nullptr;
  caja = nullptr;
  TiposEntSal = nullptr;
  ES = nullptr;
  HT = nullptr;
  VFact = nullptr;
  ListVent = nullptr;
  VentaArticulos = nullptr;
  Entradas = nullptr;
  Cad = nullptr;
  Salid = nullptr;
  Etiq = nullptr;
  CTicket = nullptr;
  CBase = nullptr;
  ConfigOtros = nullptr;
  ListSalidas = nullptr;
  ListaArqueos = nullptr;
  ListaCaducados = nullptr;
  Format = nullptr;
  estadisticasDialog = nullptr;
  estadisticasAfluenciaDialog = nullptr;
  estadisticasTiendasDialog = nullptr;
  estadisticasProductosDialog = nullptr;
  estadisticasStockMuertoDialog = nullptr;
  estadisticasClientesDialog = nullptr;
  estadisticasMermasDialog = nullptr;
  inventarioDialog = nullptr;
  Director = nullptr;
  Sucursal = nullptr;

  genVales = nullptr;
  editatImpuestos = nullptr;

  // SEC-01: Mantener la conexión seleccionada en Login (o "DB" por defecto si está vacía)
  if (conf->getConexionLocal().isEmpty()) {
      conf->setConexionLocal("DB");
  }

  // Reflejar en el título de la ventana la versión y la tienda conectada actualmente
  QString nombreTiendaActiva = base.nombreConexionLocal();
  if (nombreTiendaActiva.isEmpty() || nombreTiendaActiva == "DB") {
      nombreTiendaActiva = conf->getConexionLocal();
  }
  setWindowTitle(tr("Tienda v3.0 — %1").arg(nombreTiendaActiva));

  /******************************************************************************
   * CARGAR CONFIGURACIÓN GLOBAL
   * Lee opciones como precios_locales para mostrar precios locales
   * por例外 en cada tienda
   ******************************************************************************/
  QMap<QString, QVariant> config = base.leerConfiguracion();
  conf->setUsarPreciosLocales(config.value("precios_locales").toBool());

  /******************************************************************************
   * INICIALIZAR SISTEMA DE PERMISOS
   * Carga los permisos de la tabla 'permisos' según el rol del usuario
   ******************************************************************************/
  GestorPermisos::inicializar(conf->getConexionLocal());

  /******************************************************************************
   * CREAR TABLAS SI NO EXISTEN
   * Tablas necesarias para el funcionamiento de la app:
   *  - encargos: pedidos de clientes pendientes
   *  - historico_stock: control de cambios de stock
   *  - proveedores: catálogo de proveedores
   *  - precios_tienda: precios por excepción por tienda
   ******************************************************************************/
  base.ejecutarSentencia("CREATE TABLE IF NOT EXISTS `encargos` ("
                         "  `id_encargo` INT AUTO_INCREMENT PRIMARY KEY,"
                         "  `id_cliente` INT DEFAULT '0',"
                         "  `cod_articulo` VARCHAR(15) NOT NULL,"
                         "  `cantidad` INT NOT NULL,"
                         "  `fecha_encargo` DATETIME DEFAULT CURRENT_TIMESTAMP,"
                         "  `notas` VARCHAR(255) DEFAULT NULL,"
                         "  `empleado` VARCHAR(100) DEFAULT NULL,"
                         "  `anticipo` DOUBLE(10,2) DEFAULT '0.00',"
                         "  `forma_pago` VARCHAR(50) DEFAULT 'Efectivo',"
                         "  `estado` ENUM('Pendiente', 'Recibido', "
                         "'Entregado', 'Cancelado') DEFAULT 'Pendiente'"
                         ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;",
                         conf->getConexionLocal());

  // Añadimos campos para el seguimiento de forma de pago y devoluciones si la tabla ya existía
  base.ejecutarSentencia("ALTER TABLE `encargos` ADD COLUMN IF NOT EXISTS `forma_pago` VARCHAR(50) DEFAULT 'Efectivo';",
                         conf->getConexionLocal());
  base.ejecutarSentencia("ALTER TABLE `encargos` ADD COLUMN IF NOT EXISTS `dev_fecha` DATETIME DEFAULT NULL;",
                         conf->getConexionLocal());
  base.ejecutarSentencia("ALTER TABLE `encargos` ADD COLUMN IF NOT EXISTS `dev_forma_pago` VARCHAR(50) DEFAULT NULL;",
                         conf->getConexionLocal());
  base.ejecutarSentencia("ALTER TABLE `encargos` ADD COLUMN IF NOT EXISTS `dev_anticipo` DOUBLE(10,2) DEFAULT '0.00';",
                         conf->getConexionLocal());

  // Tabla para almacenar las líneas de productos individuales de encargos multiproducto
  base.ejecutarSentencia("CREATE TABLE IF NOT EXISTS `encargos_lineas` ("
                         "  `id` INT AUTO_INCREMENT PRIMARY KEY,"
                         "  `id_encargo` INT NOT NULL,"
                         "  `cod_articulo` VARCHAR(15) NOT NULL,"
                         "  `descripcion` VARCHAR(255) NOT NULL,"
                         "  `cantidad` INT NOT NULL DEFAULT 1,"
                         "  `pvp` DOUBLE(10,2) DEFAULT '0.00',"
                         "  INDEX `idx_encargo` (`id_encargo`)"
                         ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;",
                         conf->getConexionLocal());

  base.ejecutarSentencia("CREATE TABLE IF NOT EXISTS `historico_stock` ("
                         "  `id` INT AUTO_INCREMENT PRIMARY KEY,"
                         "  `ean` VARCHAR(15) NOT NULL,"
                         "  `lote` VARCHAR(50),"
                         "  `fecha_caducidad_ant` DATE,"
                         "  `fecha_caducidad_new` DATE,"
                         "  `stock_ant` DOUBLE(10,2),"
                         "  `stock_new` DOUBLE(10,2),"
                         "  `motivo` VARCHAR(255),"
                         "  `notas` VARCHAR(255),"
                         "  `usuario` VARCHAR(100),"
                         "  `fecha_hora` DATETIME DEFAULT CURRENT_TIMESTAMP"
                         ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;",
                         conf->getConexionLocal());

  // Asegurar que la tabla historico_stock tiene el campo notas
  base.ejecutarSentencia(
      "ALTER TABLE `historico_stock` ADD COLUMN IF NOT EXISTS "
      "`notas` VARCHAR(255);",
      conf->getConexionLocal());

  base.ejecutarSentencia("CREATE TABLE IF NOT EXISTS `proveedores` ("
                         "  `idProveedor` INT PRIMARY KEY,"
                         "  `nombre` VARCHAR(255),"
                         "  `nif` VARCHAR(20),"
                         "  `direccion` VARCHAR(255),"
                         "  `cp` VARCHAR(10),"
                         "  `localidad` VARCHAR(100),"
                         "  `provincia` VARCHAR(100),"
                         "  `representante` VARCHAR(100),"
                         "  `telefonor` VARCHAR(20),"
                         "  `mailr` VARCHAR(100),"
                         "  `telefono` VARCHAR(20),"
                         "  `mail` VARCHAR(100),"
                         "  `descuento` DOUBLE(10,2) DEFAULT '0.00',"
                         "  `fechaUltimaCompra` DATE DEFAULT '2000-01-01',"
                         "  `formapago` INT DEFAULT '0',"
                         "  `notas` TEXT"
                         ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;",
                         conf->getConexionLocal());

  // Nueva tabla para precios locales por excepción
  base.ejecutarSentencia("CREATE TABLE IF NOT EXISTS `precios_tienda` ("
                         "  `cod_articulo` VARCHAR(15) PRIMARY KEY,"
                         "  `pvp` DOUBLE(10,3) DEFAULT '0.000',"
                         "  `precio_venta` DOUBLE(10,3) DEFAULT '0.000'"
                         ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;",
                         conf->getConexionLocal());

  // Tabla y trigger para registrar el historial de precios (Opción B)
  base.ejecutarSentencia("CREATE TABLE IF NOT EXISTS `historico_precios` ("
                         "  `id` INT AUTO_INCREMENT PRIMARY KEY,"
                         "  `cod_articulo` VARCHAR(64) NOT NULL,"
                         "  `tipo` VARCHAR(20) NOT NULL,"
                         "  `precio_viejo` DOUBLE(10,3),"
                         "  `precio_nuevo` DOUBLE(10,3),"
                         "  `fecha_cambio` DATETIME DEFAULT CURRENT_TIMESTAMP"
                         ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;",
                         conf->getConexionLocal());

  // Tabla para la gestión de notas y avisos de la aplicación
  base.ejecutarSentencia("CREATE TABLE IF NOT EXISTS `notas` ("
                         "  `id` INT AUTO_INCREMENT PRIMARY KEY,"
                         "  `titulo` VARCHAR(200) NOT NULL,"
                         "  `descripcion` TEXT,"
                         "  `usuario` VARCHAR(100) NOT NULL,"
                         "  `fecha_creacion` DATETIME DEFAULT CURRENT_TIMESTAMP,"
                         "  `fecha_limite` DATE DEFAULT NULL,"
                         "  `estado` ENUM('Pendiente','Completada') DEFAULT 'Pendiente',"
                         "  `prioridad` ENUM('Alta','Normal','Baja') DEFAULT 'Normal'"
                         ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;",
                         conf->getConexionLocal());

  // Tablas del sistema de Promociones y Packs de Artículos (claves UUID para
  // sincronización global entre tiendas sin colisiones de AUTO_INCREMENT).
  base.ejecutarSentencia("CREATE TABLE IF NOT EXISTS `articulo_packs` ("
                         "  `uuid` VARCHAR(36) PRIMARY KEY,"
                         "  `cod_pack` VARCHAR(15) NOT NULL,"
                         "  `cod_componente` VARCHAR(15) NOT NULL,"
                         "  `cantidad` DOUBLE(10,3) NOT NULL DEFAULT 1.000,"
                         "  `orden` INT NOT NULL DEFAULT 0,"
                         "  `updated_at` TIMESTAMP DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,"
                         "  UNIQUE KEY `uk_pack_comp` (`cod_pack`, `cod_componente`),"
                         "  INDEX `idx_pack` (`cod_pack`),"
                         "  INDEX `idx_componente` (`cod_componente`)"
                         ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;",
                         conf->getConexionLocal());

  base.ejecutarSentencia("CREATE TABLE IF NOT EXISTS `promociones` ("
                         "  `uuid` VARCHAR(36) PRIMARY KEY,"
                         "  `nombre` VARCHAR(150) NOT NULL,"
                         "  `descripcion` TEXT,"
                         "  `tipo` VARCHAR(32) NOT NULL DEFAULT 'DESCUENTO_PORCENTAJE',"
                         "  `activa` TINYINT(1) NOT NULL DEFAULT 1,"
                         "  `fecha_inicio` DATE DEFAULT NULL,"
                         "  `fecha_fin` DATE DEFAULT NULL,"
                         "  `todas_tiendas` TINYINT(1) NOT NULL DEFAULT 1,"
                         "  `acumulable` TINYINT(1) NOT NULL DEFAULT 0,"
                         "  `prioridad` INT NOT NULL DEFAULT 10,"
                         "  `cantidad_minima` DOUBLE(10,3) NOT NULL DEFAULT 1.000,"
                         "  `cantidad_lleva` INT NOT NULL DEFAULT 0,"
                         "  `cantidad_paga` INT NOT NULL DEFAULT 0,"
                         "  `unidad_descuento` INT NOT NULL DEFAULT 2,"
                         "  `descuento_porcentaje` DOUBLE(10,2) NOT NULL DEFAULT 0.00,"
                         "  `descuento_importe` DOUBLE(10,2) NOT NULL DEFAULT 0.00,"
                         "  `precio_fijo` DOUBLE(10,3) NOT NULL DEFAULT 0.000,"
                         "  `solo_clientes_fidelidad` TINYINT(1) NOT NULL DEFAULT 0,"
                         "  `aplicar_online` TINYINT(1) NOT NULL DEFAULT 0,"
                         "  `limite_unidades` INT NOT NULL DEFAULT 0,"
                         "  `unidades_usadas` INT NOT NULL DEFAULT 0,"
                         "  `creado_por` VARCHAR(100) DEFAULT NULL,"
                         "  `updated_at` TIMESTAMP DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,"
                         "  INDEX `idx_promo_activa_fechas` (`activa`, `fecha_inicio`, `fecha_fin`),"
                         "  INDEX `idx_promo_tipo` (`tipo`)"
                         ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;",
                         conf->getConexionLocal());

  base.ejecutarSentencia("CREATE TABLE IF NOT EXISTS `promocion_articulos` ("
                         "  `uuid` VARCHAR(36) PRIMARY KEY,"
                         "  `promo_uuid` VARCHAR(36) NOT NULL,"
                         "  `cod_articulo` VARCHAR(15) NOT NULL,"
                         "  `rol` ENUM('DISPARADOR','REGALO') NOT NULL DEFAULT 'DISPARADOR',"
                         "  `cantidad` DOUBLE(10,3) NOT NULL DEFAULT 1.000,"
                         "  `descuento_regalo` DOUBLE(10,2) NOT NULL DEFAULT 100.00,"
                         "  `updated_at` TIMESTAMP DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,"
                         "  UNIQUE KEY `uk_pa_promo_art_rol` (`promo_uuid`, `cod_articulo`, `rol`),"
                         "  INDEX `idx_pa_promo` (`promo_uuid`),"
                         "  INDEX `idx_pa_art` (`cod_articulo`)"
                         ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;",
                         conf->getConexionLocal());

  base.ejecutarSentencia("CREATE TABLE IF NOT EXISTS `promocion_tiendas` ("
                         "  `uuid` VARCHAR(36) PRIMARY KEY,"
                         "  `promo_uuid` VARCHAR(36) NOT NULL,"
                         "  `id_tienda` INT NOT NULL,"
                         "  `disponible` TINYINT(1) NOT NULL DEFAULT 1,"
                         "  `updated_at` TIMESTAMP DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,"
                         "  UNIQUE KEY `uk_pt_promo_tienda` (`promo_uuid`, `id_tienda`),"
                         "  INDEX `idx_pt_promo` (`promo_uuid`),"
                         "  INDEX `idx_pt_tienda` (`id_tienda`)"
                         ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;",
                         conf->getConexionLocal());

  // Tabla local auxiliar (no sincronizada) para rastrear las líneas modificadas
  // o insertadas automáticamente por el motor de promociones en el TPV.
  base.ejecutarSentencia("CREATE TABLE IF NOT EXISTS `tpv_lineas_promo` ("
                         "  `id_linea_tmp` INT PRIMARY KEY,"
                         "  `orden` INT NOT NULL,"
                         "  `tipo_registro` ENUM('MODIFICADA','REGALO_AUTO','DTO_AUTO') NOT NULL,"
                         "  `promo_uuid` VARCHAR(36) NOT NULL,"
                         "  `precio_orig` DOUBLE DEFAULT NULL,"
                         "  `descuento_orig` DOUBLE DEFAULT NULL,"
                         "  `totallinea_orig` DOUBLE DEFAULT NULL,"
                         "  `unidades_consumidas` INT NOT NULL DEFAULT 0,"
                         "  INDEX `idx_tlp_orden` (`orden`)"
                         ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_unicode_ci;",
                         conf->getConexionLocal());

  // Solo el puesto principal de la tienda ejecuta recreación de triggers y migraciones DDL al arranque,
  // evitando bloqueos de metadatos y condiciones de carrera cuando se abren TPVs secundarios o sesiones remotas.
  if (conf->esPuestoPrincipal()) {
    base.ejecutarSentencia("DROP TRIGGER IF EXISTS `set_tienda_origen_precio`", conf->getConexionLocal());
    base.ejecutarSentencia(
        "CREATE TRIGGER `set_tienda_origen_precio` BEFORE UPDATE ON `articulos` "
        "FOR EACH ROW "
        "BEGIN "
        "  IF @skip_sync IS NULL OR @skip_sync = 0 THEN "
        "    IF NEW.pvp <> OLD.pvp OR NEW.precio_compra <> OLD.precio_compra THEN "
        "      SET NEW.id_tienda_origen = (SELECT id FROM tiendas WHERE local = 1 LIMIT 1); "
        "    END IF; "
        "  END IF; "
        "END;",
        conf->getConexionLocal());

    base.ejecutarSentencia("DROP TRIGGER IF EXISTS `log_cambio_precio`", conf->getConexionLocal());
    base.ejecutarSentencia(
        "CREATE TRIGGER `log_cambio_precio` AFTER UPDATE ON `articulos` "
        "FOR EACH ROW "
        "BEGIN "
        "  IF NEW.pvp <> OLD.pvp THEN "
        "    INSERT INTO historico_precios (cod_articulo, tipo, precio_viejo, precio_nuevo, fecha_cambio) "
        "    VALUES (NEW.cod, 'PVP', OLD.pvp, NEW.pvp, NOW()); "
        "  END IF; "
        "  IF NEW.precio_compra <> OLD.precio_compra THEN "
        "    INSERT INTO historico_precios (cod_articulo, tipo, precio_viejo, precio_nuevo, fecha_cambio) "
        "    VALUES (NEW.cod, 'COSTO', OLD.precio_compra, NEW.precio_compra, NOW()); "
        "  END IF; "
        "END;",
        conf->getConexionLocal());

    // Asegurar que la tabla configuracion tiene el campo precios_locales
    base.ejecutarSentencia("ALTER TABLE `configuracion` ADD COLUMN IF NOT EXISTS "
                           "`precios_locales` TINYINT(1) DEFAULT '0';",
                           conf->getConexionLocal());

    // Asegurar que la tabla configuracion tiene los campos para las teclas
    // rápidas de vendedores
    base.ejecutarSentencia("ALTER TABLE `configuracion` ADD COLUMN IF NOT EXISTS "
                           "`vendedor_f1` INT DEFAULT NULL;",
                           conf->getConexionLocal());
    base.ejecutarSentencia("ALTER TABLE `configuracion` ADD COLUMN IF NOT EXISTS "
                           "`vendedor_f2` INT DEFAULT NULL;",
                           conf->getConexionLocal());
    base.ejecutarSentencia("ALTER TABLE `configuracion` ADD COLUMN IF NOT EXISTS "
                           "`vendedor_f3` INT DEFAULT NULL;",
                           conf->getConexionLocal());
    base.ejecutarSentencia("ALTER TABLE `configuracion` ADD COLUMN IF NOT EXISTS "
                           "`vendedor_f4` INT DEFAULT NULL;",
                           conf->getConexionLocal());

    // SEC-02: Añadir columna salt a la tabla usuarios para hashing de contraseñas
    base.ejecutarSentencia("ALTER TABLE `usuarios` ADD COLUMN IF NOT EXISTS "
                           "`salt` VARCHAR(64) DEFAULT NULL;",
                           conf->getConexionLocal());

    // SEC-02: Ampliar el tamaño de la columna clave a VARCHAR(64) para guardar hashes SHA-256 sin truncar
    base.ejecutarSentencia("ALTER TABLE `usuarios` MODIFY COLUMN `clave` VARCHAR(64) NOT NULL;",
                           conf->getConexionLocal());

    // Asegurar que la tabla verifactu_logs tiene el campo estado_envio (por defecto 1 = Enviado para registros anteriores)
    base.ejecutarSentencia("ALTER TABLE `verifactu_logs` ADD COLUMN IF NOT EXISTS "
                           "`estado_envio` INT DEFAULT '1';",
                           conf->getConexionLocal());

    // Asegurar que la tabla articulos tiene el indicador es_pack para artículos compuestos
    base.ejecutarSentencia("ALTER TABLE `articulos` ADD COLUMN IF NOT EXISTS "
                           "`es_pack` TINYINT(1) NOT NULL DEFAULT 0;",
                           conf->getConexionLocal());

    // Asegurar columnas de límite global de usos/unidades en promociones y tracking local
    base.ejecutarSentencia("ALTER TABLE `promociones` ADD COLUMN IF NOT EXISTS "
                           "`limite_unidades` INT NOT NULL DEFAULT 0;",
                           conf->getConexionLocal());
    base.ejecutarSentencia("ALTER TABLE `promociones` ADD COLUMN IF NOT EXISTS "
                           "`unidades_usadas` INT NOT NULL DEFAULT 0;",
                           conf->getConexionLocal());
    base.ejecutarSentencia("ALTER TABLE `tpv_lineas_promo` ADD COLUMN IF NOT EXISTS "
                           "`unidades_consumidas` INT NOT NULL DEFAULT 0;",
                           conf->getConexionLocal());

    // Unificar colación de tablas de promociones y packs a utf8mb4_unicode_ci
    // para evitar ERROR 1267 al cruzar con articulos, lotes, tiendas o lineasticket_tmp.
    {
      const QStringList tablasColacion = {
          "articulo_packs", "promociones", "promocion_articulos",
          "promocion_tiendas", "tpv_lineas_promo"};
      QSqlDatabase dbLocal = QSqlDatabase::database(conf->getConexionLocal());
      for (const QString &t : tablasColacion) {
        QSqlQuery qCol(dbLocal);
        qCol.prepare("SELECT TABLE_COLLATION FROM information_schema.TABLES "
                     "WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = ?");
        qCol.addBindValue(t);
        if (qCol.exec() && qCol.next() &&
            qCol.value(0).toString() != QLatin1String("utf8mb4_unicode_ci")) {
          base.ejecutarSentencia(
              QString("ALTER TABLE `%1` CONVERT TO CHARACTER SET utf8mb4 "
                      "COLLATE utf8mb4_unicode_ci;")
                  .arg(t),
              conf->getConexionLocal());
        }
      }
    }
  }

  /******************************************************************************
   * CONEXIÓN MAESTRA (NUBE)
   * Si la conexión local es diferente de la master,某些botones
   * que solo funcionan en la master se deshabilitan
   ******************************************************************************/
  QString conexionMaster = base.nombreConexionMaster();
  conf->setConexionMaster(conexionMaster);
  ui->pushButtonGenerarVales->setEnabled(true);

  /******************************************************************************
   * CARGAR LOGO DE LA TIENDA
   * Busca en el directorio configurado o usa fallbacks
   ******************************************************************************/
  cargarLogo();
  if (ui->logo) {
    ui->logo->setScaledContents(false);
    ui->logo->setAlignment(Qt::AlignCenter);
    ui->logo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    ui->logo->installEventFilter(this);
  }

  /******************************************************************************
   * GESTIÓN DE CONEXIONES REMOTAS
   * Administra la lista de tiendas y su estado de conexión
   ******************************************************************************/
  conexiones = new conexionesRemotas(this);
  conexiones->base = &base;
  ui->pushButtonConectar->setToolTip(tr("Conectar a las tiendas remotas seleccionadas.\n"
                                         "Mantén pulsado Shift al hacer clic para cambiar la selección de tiendas."));
  ui->statusBar->addPermanentWidget(ui->pushButtonConectar);

  // Botón de usuario en la barra de estado
  // Muestra el usuario actual y permite cerrar sesión
  usuario = new QPushButton(conf->getUsuario());
  usuario->setObjectName("usuarioButton");
  ui->statusBar->addPermanentWidget(usuario);
  connect(usuario, SIGNAL(clicked()), this,
          SLOT(on_pushButtonSesion_clicked()));

  /******************************************************************************
   * SPLITTER PRINCIPAL
   * Divide el espacio entre el logo y el panel de notas
   ******************************************************************************/
  mainSplitter = new QSplitter(Qt::Horizontal, ui->centralWidget);

  QWidget *logoContainer = new QWidget(mainSplitter);
  QVBoxLayout *logoLayout = new QVBoxLayout(logoContainer);
  logoLayout->setContentsMargins(0, 0, 0, 0);
  if (ui->logo) {
    logoLayout->addWidget(ui->logo);
  }
  logoContainer->setLayout(logoLayout);
  mainSplitter->addWidget(logoContainer);

  notasWidget = new NotasWidget(mainSplitter);
  mainSplitter->addWidget(notasWidget);

  /******************************************************************************
   * CONFIGURAR SPLITTER
   * Tamaño inicial: 550px logo, 450px notas
   * Handle ancho para facilitanarrastrar
   ******************************************************************************/
  mainSplitter->setSizes({550, 450});
  mainSplitter->setHandleWidth(8);
  mainSplitter->setStyleSheet(
      "QSplitter::handle { background-color: #F5F5F5; border-left: 1px solid "
      "#E0E0E0; border-right: 1px solid #E0E0E0; }"
      "QSplitter::handle:hover { background-color: #1976D2; }");
  mainSplitter->setChildrenCollapsible(true);

  QGridLayout *grid = qobject_cast<QGridLayout *>(ui->centralWidget->layout());
  if (grid) {
    grid->addWidget(mainSplitter, 1, 0);
    // Configurar factores de estiramiento: las pestañas (fila 0) ocupan solo el espacio necesario,
    // y el área principal con el splitter (fila 1) aprovecha todo el espacio vertical sobrante.
    grid->setRowStretch(0, 0);
    grid->setRowStretch(1, 1);
  }

  // Asegurar que el widget de pestañas no crezca verticalmente más allá de su tamaño recomendado
  ui->tab->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Maximum);

  btnNotifNotas = new QPushButton(tr("📋 Notas: 0"), this);
  btnNotifNotas->setFlat(true);
  btnNotifNotas->setCursor(Qt::PointingHandCursor);
  btnNotifNotas->setStyleSheet(
      "font-weight: bold; color: #558b2f; padding: 0 10px;");
  ui->statusBar->addPermanentWidget(btnNotifNotas);

  // Indicador/notificación de pedidos online (WooCommerce) pendientes de pasar al TPV
  btnNotifPedidosWeb = new QPushButton(tr("🛒 Pedidos Web: 0"), this);
  btnNotifPedidosWeb->setFlat(true);
  btnNotifPedidosWeb->setCursor(Qt::PointingHandCursor);
  btnNotifPedidosWeb->setStyleSheet(
      "font-weight: bold; color: #558b2f; padding: 0 10px;");
  btnNotifPedidosWeb->setVisible(false);
  ui->statusBar->addPermanentWidget(btnNotifPedidosWeb);
  connect(btnNotifPedidosWeb, &QPushButton::clicked, this,
          &Tienda::onBtnNotifPedidosWebClicked);

  m_wcMonitor = new WooCommerceClient(this);
  m_timerPedidosWeb = new QTimer(this);
  connect(m_timerPedidosWeb, &QTimer::timeout, this,
          &Tienda::comprobarPedidosOnlinePendientes);
  configurarMonitorPedidosWeb();
  QTimer::singleShot(8000, this, &Tienda::comprobarPedidosOnlinePendientes);

  connect(notasWidget, &NotasWidget::pendingCountChanged, this,
          &Tienda::actualizarNotificacionNotas);

  // --- Inicialización del Sistema de Sincronización Nube ---
  managerSync = new SyncManager(this);
  labelEstadoNube = new QLabel("Nube: 🔴", this);
  labelEstadoNube->setStyleSheet(
      "font-weight: bold; color: #c62828; padding: 0 10px;");
  ui->statusBar->addPermanentWidget(labelEstadoNube);

  // Conectar cambios de estado de conexión
  connect(managerSync, &SyncManager::conexionRecuperada, this, [this]() {
    labelEstadoNube->setText("Nube: 🟢");
    labelEstadoNube->setStyleSheet(
        "font-weight: bold; color: #388e3c; padding: 0 10px;");
    ui->statusBar->showMessage(tr("Conexión con la nube establecida"), 3000);
  });

  connect(managerSync, &SyncManager::conexionPerdida, this, [this]() {
    labelEstadoNube->setText("Nube: 🔴");
    labelEstadoNube->setStyleSheet(
        "font-weight: bold; color: #d32f2f; padding: 0 10px;");
    ui->statusBar->showMessage(tr("Conexión con la nube perdida"), 3000);
  });

  // Mostrar aviso al terminar una sincronización exitosa
  connect(managerSync, &SyncManager::syncCompletado, this,
          [this](int subidos, int bajados) {
            if (subidos > 0 || bajados > 0) {
              ui->statusBar->showMessage(
                  tr("Sincronización: %1 subidos, %2 bajados")
                      .arg(subidos)
                      .arg(bajados),
                  5000);
            }
          });

  // Arrancar el mánager (triggers, cola y timers)
  managerSync->iniciar();
  connect(notasWidget, &NotasWidget::hideRequested, this,
          &Tienda::onToggleNotas);
  connect(btnNotifNotas, &QPushButton::clicked, this, &Tienda::onToggleNotas);

  notasWidget->refrescar();

  // Lambda auxiliar para capturar parámetros de conexión en el hilo GUI y procesar reenvíos en hilo secundario de forma segura
  auto lanzarVerifactuAsync = [this]() {
    QSqlDatabase dbLocalGui = QSqlDatabase::database(conf->getConexionLocal());
    verifactuClass::DbConnectionParams params;
    params.driver = dbLocalGui.driverName();
    params.host = dbLocalGui.hostName();
    params.port = dbLocalGui.port();
    params.dbName = dbLocalGui.databaseName();
    params.user = dbLocalGui.userName();
    params.pass = dbLocalGui.password();
    QThreadPool::globalInstance()->start([params]() {
      verifactuClass::procesarEnviosPendientes(params);
    });
  };

  // Configurar temporizador para reenvío automático de VeriFactu cada 1 hora
  verifactuTimer = new QTimer(this);
  connect(verifactuTimer, &QTimer::timeout, this, lanzarVerifactuAsync);
  verifactuTimer->start(3600000); // 1 hora (3600000 ms)

  // Realizar un primer reenvío automático al arrancar la aplicación (con un pequeño delay de 5 segundos)
  QTimer::singleShot(5000, this, lanzarVerifactuAsync);

  // Botones dinámicos para nuevas opciones de configuración
  btnEditorPermisos = new QPushButton(tr("Editor de Permisos"), this);
  btnVerifactu = new QPushButton(tr("VeriFactu"), this);
  btnVisorLog = new QPushButton(tr("Visor de Logs"), this);
  btnVerificarBD = new QPushButton(tr("Verificar BD"), this);

  QGridLayout *configLayout =
      qobject_cast<QGridLayout *>(ui->tabConfig->layout());
  if (configLayout) {
    // Los añado a la segunda fila (row 1) del layout de configuración
    configLayout->addWidget(btnEditorPermisos, 1, 1);
    configLayout->addWidget(btnVerifactu, 1, 2);
    configLayout->addWidget(btnVisorLog, 1, 3);
    configLayout->addWidget(btnVerificarBD, 1, 4);
  }

  connect(btnEditorPermisos, &QPushButton::clicked, this, [this]() {
    EditorPermisos dial(conf->getRol(), conf->getConexionLocal(), this);
    dial.exec();
  });

  connect(btnVerifactu, &QPushButton::clicked, this, [this]() {
    VerifactuDialog dial(this);
    dial.exec();
  });

  connect(btnVisorLog, &QPushButton::clicked, this, [this]() {
    VisorLog dial(this);
    dial.exec();
  });

  connect(btnVerificarBD, &QPushButton::clicked, this, [this]() {
    VerificadorBaseDatos dial(this);
    dial.exec();
  });

  // Botón para iniciar el Gestor de Encargos desde la pantalla principal
  btnEncargosMain = new QPushButton(tr("Gestor de Encargos"), this);
  btnEncargosMain->setIcon(style()->standardIcon(QStyle::SP_FileDialogContentsView));
  QGridLayout *pedidosLayout = qobject_cast<QGridLayout *>(ui->TabPedidos->layout());
  if (pedidosLayout) {
    pedidosLayout->addWidget(btnEncargosMain, 0, 6);
  }
  connect(btnEncargosMain, &QPushButton::clicked, this, [this]() {
    GestorEncargosDialog dial("", this);
    dial.exec();
  });

  base.insertarLog(conf->getConexionLocal(), "Info", conf->getUsuario(),
                   "Inicio programa ");
  conf->setNombreconexiones(conexiones->lista());
  
  // -- Monitor Inteligente de Caducidades --
  m_recomendacionesActivas.clear();
  btnMonitorCaducidades = new QPushButton("🔍 Analizar Caducidades Inteligente", this);
  btnMonitorCaducidades->setStyleSheet("background-color: #f1c40f; color: black; font-weight: bold; border-radius: 5px; padding: 5px; margin-right: 10px;");
  ui->statusBar->addPermanentWidget(btnMonitorCaducidades);
  connect(btnMonitorCaducidades, &QPushButton::clicked, this, &Tienda::onBtnMonitorCaducidadesClicked);
  
  // -- Asistente Inteligente IA (Ollama) --
  btnAsistenteIA = new QPushButton("🤖 Asistente IA (F12)", this);
  btnAsistenteIA->setStyleSheet("background-color: #2980b9; color: white; font-weight: bold; border-radius: 5px; padding: 5px; margin-right: 10px;");
  btnAsistenteIA->setToolTip("Abrir el Asistente Inteligente TPV (Atajo: F12 o Ctrl+I)");
  ui->statusBar->addPermanentWidget(btnAsistenteIA);
  connect(btnAsistenteIA, &QPushButton::clicked, this, &Tienda::onBtnAsistenteIAClicked);

  // Atajos de teclado para el asistente
  QShortcut *shortcutF12 = new QShortcut(QKeySequence(Qt::Key_F12), this);
  connect(shortcutF12, &QShortcut::activated, this, &Tienda::onBtnAsistenteIAClicked);
  QShortcut *shortcutCtrlI = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_I), this);
  connect(shortcutCtrlI, &QShortcut::activated, this, &Tienda::onBtnAsistenteIAClicked);

  // Aplicar usuario autenticado y permisos granulares de inicio
  usuario->setText(conf->getUsuario());
  permisos(conf->getRol());
}

/******************************************************************************
 * DESTRUCTOR
 * Pregunta si quieres hacer copia de seguridad antes de cerrar
 * Registra el cierre en el log y libera memoria
 ******************************************************************************/
void Tienda::closeEvent(QCloseEvent *event) {
  // Preguntar por la copia de seguridad mientras el bucle de eventos sigue activo
  int respuesta = QMessageBox::warning(
      this, tr("Salir de la aplicación"),
      tr("¿Quieres hacer una copia de seguridad antes de cerrar?"),
      QMessageBox::Yes | QMessageBox::No);

  if (respuesta == QMessageBox::Yes) {
    base.insertarLog(conf->getConexionLocal(), "Info", conf->getUsuario(),
                     "Copia de seguridad iniciada al cerrar");
    on_pushButtonCopia_clicked();
  }

  // Cerrar ventanas flotantes e independientes antes de cerrar la ventana principal
  if (T) {
    T->close();
  }
  if (m_dialogAsistenteIA) {
    m_dialogAsistenteIA->close();
  }
  if (m_dialogNotasFlotante) {
    m_dialogNotasFlotante->close();
  }

  QMainWindow::closeEvent(event);
}

Tienda::~Tienda() {
  // Detener y esperar hilos hijos en ejecución (p.ej. MonitorCaducidades)
  // antes de destruir Tienda para evitar QThread: Destroyed while still running.
  const auto hilos = findChildren<QThread *>();
  for (QThread *th : hilos) {
    if (th && th->isRunning()) {
      th->quit();
      th->wait(3000);
    }
  }

  // Liberar ventanas sin padre antes de destruir conf
  delete T;
  T = nullptr;
  delete m_dialogAsistenteIA;
  m_dialogAsistenteIA = nullptr;
  delete m_dialogNotasFlotante;
  m_dialogNotasFlotante = nullptr;

  if (conf) {
    base.insertarLog(conf->getConexionLocal(), "Info", conf->getUsuario(),
                     "Fin del programa ");
  }

  delete conf; // Liberar configuración global
  conf = nullptr;
  delete ui;   // Liberar interfaz generada por Qt
}

void Tienda::cerrarAplicacion() {
  this->close();
}

void Tienda::on_ventasButton_clicked() {
  if (T && T->isVisible()) {
    T->raise();
    T->activateWindow();
    return;
  }
  T = new Tpv();
  connect(T, SIGNAL(cerrar_tpv()), this, SLOT(activar_btn_tpv()));

  T->showMaximized();

  return;
}

/******************************************************************************
 * @brief Aplica permisos del rol a los widgets de la ventana principal
 *
 * Mapa de permisos: cada clave → widget controlado
 * Para añadir nueva funcionalidad:
 *   1. Añadir entrada al mapa (clave → widget)
 *   2. Insertar fila en tabla MySQL 'permisos' para los roles con acceso
 *
 * @param rol Rol del usuario (-1 = sin sesión, 0 =admin, etc.)
 ******************************************************************************/
void Tienda::permisos(int rol) {
  // Lista de pares (clave de permiso → widget que controla).
  // Se usa QList<QPair> en lugar de QMap para permitir múltiples widgets bajo
  // la misma clave (p. ej. "estadisticas") sin sobrescribirse.
  QList<QPair<QString, QWidget *>> mapa = {
      {"ventas", ui->ventasButton},
      {"articulos", ui->pushButtonArticulos},
      {"articulos.catalogador_ia", ui->pushButtonCatalogadorIA},
      {"articulos.fotos_masivo", ui->pushButtonFotosMasivo},
      {"articulos.sync_imagenes", ui->pushButtonSyncImagenes},
      {"articulos.unificar", ui->pushButtonUnificarGlobal},
      {"familias", ui->pushButtonFamilias},
      {"fabricantes", ui->pushButtonFabricantes},
      {"clientes", ui->pushButtonClientes},
      {"proveedores", ui->pushButtonProveedores},
      {"formas_pago", ui->pushButtonFormasPago},
      {"usuarios", ui->pushButtonUsuarios},
      {"tiendas", ui->pushButtonTiendas},
      {"formatos", ui->pushButtonFormatos},
      {"tipos_entrada_salida", ui->pushButtonEntradaSalida},
      {"etiquetas", ui->pushButtonEtiquetas},
      {"entradas", ui->pushButtonEntradas},
      {"salidas", ui->pushButtonSalidas},
      {"venta_articulos", ui->pushButtonVentaArticulos},
      {"caducidades", ui->pushButtonCaducidades},
      {"caducidades", btnMonitorCaducidades},

      {"movimientos", ui->movimientosButton},
      {"tickets", ui->pushButtonTickets},
      {"facturas", ui->pushButtonFacturas},
      {"albaranes", ui->pushButtonAlbaranes},
      {"facturar", ui->pushButtonFacturar},
      {"gestionar_pedidos", ui->pushButtonGestionar},
      {"cajas", ui->cajasButton},
      {"generar_vales", ui->pushButtonGenerarVales},
      {"promociones", ui->pushButtonPromociones},
      {"tienda_online", ui->pushButtonTiendaOnline},

      {"listado_ventas", ui->listadoVentasButton},
      {"listado_movimientos", ui->pushButtonListadoMovimientos},
      {"listado_arqueos", ui->pushButtonListadoArqueos},
      {"listado_caducados", ui->pushButtonCaducados_2},
      {"estadisticas", ui->pushButtonEstadisticas},
      {"estadisticas", ui->pushButtonEstadisticasAfluencia},
      {"estadisticas", ui->pushButtonEstadisticasTiendas},
      {"estadisticas", ui->pushButtonEstadisticasProductos},
      {"estadisticas", ui->pushButtonEstadisticasStockMuerto},
      {"estadisticas", ui->pushButtonEstadisticasClientes},
      {"estadisticas", ui->pushButtonEstadisticasMermas},
      {"inventario", ui->pushButtonEstadisticasInventario},
      {"config_ticket", ui->pushButtonTicket},
      {"configuracion", ui->pushButtonConfiguracion},
      {"config_woocommerce", ui->pushButtonConfigWooCommerce},
      {"informes", ui->pushButtonInformes},
      {"impuestos", ui->pushButtonImpuestos},
      {"copia_seguridad", ui->pushButtonCopia},
      {"conectar", ui->pushButtonConectar},
      {"config_base", this->findChild<QWidget *>("pushButtonConfigDB")},
      {"config_local", ui->pushButtonConfigLocal},
      {"tab_config", ui->tabConfig},
      {"preparar", ui->pushButtonPreparar},
      {"notas", btnNotifNotas},
      {"editor_permisos", btnEditorPermisos},
      {"verifactu", btnVerifactu},
      {"visor_log", btnVisorLog},
      {"verificar_bd", btnVerificarBD},
      {"encargos", btnEncargosMain},
      {"asistente_ia", btnAsistenteIA},
  };

  // Caso especial: sin sesión → todo bloqueado
  if (rol < 0) {
    for (const auto &par : std::as_const(mapa)) {
      if (par.second)
        par.second->setEnabled(false); // guard: widget puede ser nullptr
    }
    if (btnAsistenteIA)
      btnAsistenteIA->setEnabled(false);
    // Sin sesión: ocultar y deshabilitar badge de pedidos web y detener monitor
    if (btnNotifPedidosWeb) {
      btnNotifPedidosWeb->setVisible(false);
      btnNotifPedidosWeb->setEnabled(false);
    }
    if (m_timerPedidosWeb)
      m_timerPedidosWeb->stop();
    ui->pushButtonSesion->setEnabled(true);
    usuario->setEnabled(true);
    if (notasWidget) {
      notasWidget->aplicarPermisos();
    }
    return;
  }

  // Caso normal: consultar al GestorPermisos para cada widget
  for (const auto &par : std::as_const(mapa)) {
    if (par.second)
      par.second->setEnabled(
          conf->permisos()->tiene(par.first)); // guard: widget puede ser nullptr
  }
  // Refrescar también los permisos internos del widget de notas
  if (notasWidget) {
    notasWidget->aplicarPermisos();
  }

  // Reconfigurar monitor/badge de pedidos web según el permiso tienda_online
  configurarMonitorPedidosWeb();
  if (conf && conf->permisos() && conf->permisos()->tiene("tienda_online")) {
    comprobarPedidosOnlinePendientes();
  }

  // Botón de sesión y usuario siempre accesibles
  ui->pushButtonSesion->setEnabled(true);
  usuario->setEnabled(true);
}
void Tienda::activar_btn_tpv() { T = nullptr; }

void Tienda::onToggleNotas() {
  if (notasWidget->isVisible()) {
    notasWidget->hide();
    btnNotifNotas->setToolTip(tr("Mostrar panel de notas"));
  } else {
    notasWidget->show();
    btnNotifNotas->setToolTip(tr("Ocultar panel de notas"));
    // Restaurar tamaño si estaba colapsado
    mainSplitter->setSizes({550, 450});
  }
}

void Tienda::actualizarNotificacionNotas(int count) {
  btnNotifNotas->setText(QString(tr("📋 Notas: %1")).arg(count));
  if (count > 0) {
    btnNotifNotas->setStyleSheet(
        "QPushButton { font-weight: bold; color: white; background-color: "
        "#d32f2f; "
        "border-radius: 10px; padding: 2px 10px; margin: 2px; }"
        "QPushButton:hover { background-color: #b71c1c; }");
  } else {
    btnNotifNotas->setStyleSheet("QPushButton { font-weight: bold; color: "
                                 "#558b2f; background-color: transparent; "
                                 "padding: 0 10px; }"
                                 "QPushButton:hover { color: #33691e; }");
  }
}

void Tienda::on_pushButtonUsuarios_clicked() {
  if (!U) {
    U = new Ususarios(this);
    U->setAttribute(Qt::WA_DeleteOnClose);
    connect(U, &QObject::destroyed, this, [this]() { U = nullptr; });
  }
  U->show();
  U->raise();
  U->activateWindow();
}

void Tienda::on_pushButtonArticulos_clicked() {
  if (!A) {
    A = new Articulos(this);
    A->setAttribute(Qt::WA_DeleteOnClose);
    connect(A, &QObject::destroyed, this, [this]() { A = nullptr; });
  }
  A->show();
  A->raise();
  A->activateWindow();
}

void Tienda::on_pushButtonCatalogadorIA_clicked() {
  // Comprobación defensiva de permisos para catalogador masivo con IA
  if (conf && conf->permisos() && !conf->permisos()->tiene("articulos.catalogador_ia")) {
    QMessageBox::warning(this, tr("Permiso denegado"),
                         tr("No tiene permiso para utilizar el catalogador IA masivo."));
    return;
  }
  DialogEnriquecimientoMasivo dlg(this);
  dlg.exec();
}

void Tienda::on_pushButtonFotosMasivo_clicked() {
  // Comprobación defensiva de permisos para asignación masiva de fotos
  if (conf && conf->permisos() && !conf->permisos()->tiene("articulos.fotos_masivo")) {
    QMessageBox::warning(this, tr("Permiso denegado"),
                         tr("No tiene permiso para utilizar la asignación masiva de fotos."));
    return;
  }
  DialogFotosMasivo dlg(this);
  dlg.exec();
}

void Tienda::on_pushButtonSyncImagenes_clicked() {
  // Comprobación defensiva de permisos para sincronización de imágenes
  if (conf && conf->permisos() &&
      !conf->permisos()->tiene("articulos.sync_imagenes")) {
    QMessageBox::warning(
        this, tr("Permiso denegado"),
        tr("No tiene permiso para sincronizar imágenes entre equipos."));
    return;
  }
  DialogSyncImagenes dlg(this);
  dlg.exec();
}

void Tienda::on_pushButtonFamilias_clicked() {
  if (!F) {
    F = new Familias(this);
    F->setAttribute(Qt::WA_DeleteOnClose);
    connect(F, &QObject::destroyed, this, [this]() { F = nullptr; });
  }
  F->show();
  F->raise();
  F->activateWindow();
}

void Tienda::on_pushButtonFabricantes_clicked() {
  if (!Fab) {
    Fab = new Fabricantes(this);
    Fab->setAttribute(Qt::WA_DeleteOnClose);
    connect(Fab, &QObject::destroyed, this, [this]() { Fab = nullptr; });
  }
  Fab->show();
  Fab->raise();
  Fab->activateWindow();
}

void Tienda::on_pushButtonFormasPago_clicked() {
  if (!FPago) {
    FPago = new FormasPago(this);
    FPago->setAttribute(Qt::WA_DeleteOnClose);
    connect(FPago, &QObject::destroyed, this, [this]() { FPago = nullptr; });
  }
  FPago->show();
  FPago->raise();
  FPago->activateWindow();
}

void Tienda::on_pushButtonClientes_clicked() {
  if (!Cli) {
    Cli = new Clientes(this);
    Cli->setAttribute(Qt::WA_DeleteOnClose);
    connect(Cli, &QObject::destroyed, this, [this]() { Cli = nullptr; });
  }
  Cli->show();
  Cli->raise();
  Cli->activateWindow();
}

void Tienda::on_pushButtonProveedores_clicked() {
  Proveedores prov(this);
  prov.exec();
}

void Tienda::on_pushButtonGestionar_clicked() {
  if (!GestPed) {
    GestPed = new GestionPedidos(this);
    GestPed->setAttribute(Qt::WA_DeleteOnClose);
    connect(GestPed, &QObject::destroyed, this, [this]() { GestPed = nullptr; });
  }
  GestPed->show();
  GestPed->raise();
  GestPed->activateWindow();
}

/**
 * @brief Abre la ventana de preparación analítica de pedidos con datos de compras y ventas de la nube.
 */
void Tienda::on_pushButtonPreparar_clicked() {
  PrepararPedidos *prep = new PrepararPedidos(this);
  prep->exec();
  delete prep;
}

void Tienda::on_cajasButton_clicked() {
  Cajas dlg(this);
  dlg.exec();
}

void Tienda::on_pushButtonEntradaSalida_clicked() {
  TiposEntradasSalidas dlg(this);
  dlg.exec();
}

void Tienda::on_movimientosButton_clicked() {
  EntradaSalida dlg(this);
  dlg.exec();
}

void Tienda::on_pushButtonPromociones_clicked() {
  // Doble comprobación de permiso además de la deshabilitación del botón en permisos()
  if (!conf || !conf->permisos() || !conf->permisos()->tiene("promociones")) {
    QMessageBox::warning(this, tr("Acceso restringido"),
                         tr("Solo el administrador puede gestionar las promociones."));
    return;
  }
  DialogPromociones dlg(this);
  dlg.exec();
}

void Tienda::on_pushButtonTickets_clicked() {
  HistoricoTickets dlg(this);
  dlg.exec();
}

void Tienda::on_pushButtonFacturas_clicked() {
  VerFacturas dlg("facturas", this);
  dlg.exec();
}

void Tienda::on_listadoVentasButton_clicked() {
  ListadoVentas dlg(this);
  dlg.exec();
}

void Tienda::on_pushButtonEntradas_clicked() {
  EntradaMercancia dlg(this);
  dlg.exec();
}

void Tienda::on_pushButtonCaducidades_clicked() {
  Caducidades dlg(this);
  dlg.exec();
}

void Tienda::on_pushButtonSalidas_clicked() {
  Salidas dlg(this);
  dlg.exec();
}

void Tienda::on_pushButtonEtiquetas_clicked() {
  Etiquetas dlg(this);
  dlg.exec();
}

void Tienda::on_pushButtonEtiquetasCatalogo_clicked() {
  DialogEtiquetasCatalogo dlg(this);
  dlg.exec();
}

void Tienda::on_pushButtonTicket_clicked() {
  ConfigTicket dlg(this);
  dlg.exec();
}

void Tienda::on_pushButtonConfigDB_clicked() {
  // Abre el diálogo de configuración del servidor MariaDB en la nube
  ConfigBase dlg(this);
  dlg.exec();
}

void Tienda::on_pushButtonConfigLocal_clicked() {
  // Abre el diálogo de configuración de la base de datos local (tienda.ini)
  ConfigLocal dlg(this);
  dlg.exec();
}

void Tienda::on_pushButtonConfiguracion_clicked() {
  ConfiguracionOtros dlg(this);
  dlg.exec();
}

void Tienda::on_pushButtonConfigWooCommerce_clicked() {
  // Comprobación defensiva: configuración WooCommerce solo para autorizados
  if (!conf || !conf->permisos() ||
      !conf->permisos()->tiene("config_woocommerce")) {
    QMessageBox::warning(
        this, tr("Permiso denegado"),
        tr("Solo los administradores tienen acceso a la configuración de WooCommerce."));
    return;
  }
  DialogConfigWooCommerce dlg(this);
  connect(&dlg, &DialogConfigWooCommerce::pedidoOnlineSolicitadoParaTpv, this,
          &Tienda::abrirPedidoOnlineEnTpv);
  dlg.exec();
  configurarMonitorPedidosWeb();
  comprobarPedidosOnlinePendientes();
}

void Tienda::on_pushButtonTiendaOnline_clicked() {
  // Comprobación defensiva: Tienda Online reservada a Administradores por defecto
  if (!conf || !conf->permisos() ||
      !conf->permisos()->tiene("tienda_online")) {
    QMessageBox::warning(
        this, tr("Permiso denegado"),
        tr("De momento, la Tienda Online solo está disponible para administradores."));
    return;
  }
  DialogWooCommerce dlg(this);
  connect(&dlg, &DialogWooCommerce::pedidoOnlineSolicitadoParaTpv, this,
          &Tienda::abrirPedidoOnlineEnTpv);
  dlg.exec();
}

void Tienda::configurarMonitorPedidosWeb() {
  // Solo usuarios con permiso explícito de tienda_online ven o monitorizan pedidos web
  const bool tienePermisoOnline =
      (conf && conf->getRol() >= 0 && conf->permisos() &&
       conf->permisos()->tiene("tienda_online"));
  if (!tienePermisoOnline) {
    if (btnNotifPedidosWeb) {
      btnNotifPedidosWeb->setVisible(false);
      btnNotifPedidosWeb->setEnabled(false);
    }
    if (m_timerPedidosWeb)
      m_timerPedidosWeb->stop();
    return;
  }

  const WooCommerceConfig cfg = WooCommerceClient::cargarConfiguracion();
  if (m_wcMonitor) {
    m_wcMonitor->setConfiguracion(cfg);
  }
  const bool puedePedidos =
      (conf && conf->esTiendaPrincipal()) || cfg.permitirPedidosTiendaSecundaria;
  const bool activo =
      puedePedidos && cfg.habilitado && cfg.tieneCredenciales() &&
      cfg.notificarPedidosNuevos;
  if (btnNotifPedidosWeb) {
    btnNotifPedidosWeb->setVisible(activo);
    btnNotifPedidosWeb->setEnabled(activo);
  }
  if (!m_timerPedidosWeb)
    return;
  if (activo) {
    const int mins = (cfg.intervaloSyncMinutos > 0) ? cfg.intervaloSyncMinutos : 5;
    m_timerPedidosWeb->start(qMax(1, mins) * 60 * 1000);
  } else {
    m_timerPedidosWeb->stop();
  }
}

void Tienda::actualizarBadgePedidosWeb(int pendientes, const QString &tooltip) {
  if (!btnNotifPedidosWeb)
    return;
  btnNotifPedidosWeb->setText(tr("🛒 Pedidos Web: %1").arg(pendientes));
  btnNotifPedidosWeb->setToolTip(tooltip);
  if (pendientes > 0) {
    btnNotifPedidosWeb->setStyleSheet(
        "QPushButton { font-weight: bold; color: white; background-color: #ef6c00; "
        "border-radius: 10px; padding: 2px 10px; margin: 2px; }"
        "QPushButton:hover { background-color: #e65100; }");
  } else {
    btnNotifPedidosWeb->setStyleSheet(
        "QPushButton { font-weight: bold; color: #558b2f; background-color: transparent; "
        "padding: 0 10px; }"
        "QPushButton:hover { color: #33691e; }");
  }
}

void Tienda::comprobarPedidosOnlinePendientes() {
  // No consultar ni mostrar avisos de WooCommerce sin permiso tienda_online
  const bool tienePermisoOnline =
      (conf && conf->getRol() >= 0 && conf->permisos() &&
       conf->permisos()->tiene("tienda_online"));
  if (!tienePermisoOnline || !m_wcMonitor) {
    if (btnNotifPedidosWeb) {
      btnNotifPedidosWeb->setVisible(false);
      btnNotifPedidosWeb->setEnabled(false);
    }
    if (m_timerPedidosWeb)
      m_timerPedidosWeb->stop();
    return;
  }
  const WooCommerceConfig cfg = WooCommerceClient::cargarConfiguracion();
  m_wcMonitor->setConfiguracion(cfg);
  const bool puedePedidos =
      conf->esTiendaPrincipal() || cfg.permitirPedidosTiendaSecundaria;
  if (!puedePedidos || !cfg.habilitado || !cfg.tieneCredenciales() ||
      !cfg.notificarPedidosNuevos) {
    if (btnNotifPedidosWeb) {
      btnNotifPedidosWeb->setVisible(false);
      btnNotifPedidosWeb->setEnabled(false);
    }
    return;
  }
  if (btnNotifPedidosWeb) {
    btnNotifPedidosWeb->setVisible(true);
    btnNotifPedidosWeb->setEnabled(true);
  }

  QPointer<Tienda> self(this);
  m_wcMonitor->listarPedidos(
      QStringLiteral("pending,on-hold,processing"), QString(), 1, 100,
      [self](const WooCommerceRespuesta &resp) {
        if (!self || !resp.ok)
          return;
        if (!conf || conf->getRol() < 0 || !conf->permisos() ||
            !conf->permisos()->tiene("tienda_online"))
          return;
        const QHash<int, QString> importados = baseDatos::obtenerPedidosWebImportados(
            QSqlDatabase::database(conf->getConexionLocal()));
        const QJsonArray arr = resp.json.array();

        int pendientes = 0;
        bool hayNuevo = false;
        QStringList resumenTip;
        for (const QJsonValue &v : arr) {
          const QJsonObject o = v.toObject();
          const int oid = o.value("id").toInt();
          if (oid <= 0 || importados.contains(oid))
            continue;
          ++pendientes;
          const QString num = o.value("number").toString(QString::number(oid));
          const QJsonObject bil = o.value("billing").toObject();
          const QString cli =
              (bil.value("first_name").toString() + QLatin1Char(' ') +
               bil.value("last_name").toString())
                  .trimmed();
          resumenTip << QStringLiteral("#%1 — %2 (%3 €)")
                            .arg(num,
                                 cli.isEmpty() ? bil.value("email").toString() : cli,
                                 o.value("total").toString());
          if (!self->m_wcPedidosYaAvisados.contains(oid)) {
            self->m_wcPedidosYaAvisados.insert(oid);
            hayNuevo = true;
          }
        }

        QString tip =
            (pendientes > 0)
                ? tr("Pedidos online pendientes de pasar al TPV:\n• %1\n\nHaz clic para abrir el listado.")
                      .arg(resumenTip.mid(0, 10).join(QStringLiteral("\n• ")))
                : tr("No hay pedidos online pendientes de pasar al TPV.");
        if (resp.totalPaginas > 1) {
          tip += tr("\n\n⚠️ Hay más de 100 pedidos activos en WooCommerce (%1 páginas).").arg(resp.totalPaginas);
        }
        self->actualizarBadgePedidosWeb(pendientes, tip);

        if (hayNuevo && pendientes > 0) {
          QApplication::beep();
          self->ui->statusBar->showMessage(
              tr("🛒 ¡Tienes %1 pedido(s) online pendiente(s) de pasar al TPV!")
                  .arg(pendientes),
              12000);
        }
      });
}

void Tienda::onBtnNotifPedidosWebClicked() {
  // Comprobación defensiva: pedidos web solo con permiso tienda_online
  if (!conf || !conf->permisos() ||
      !conf->permisos()->tiene("tienda_online")) {
    QMessageBox::warning(
        this, tr("Permiso denegado"),
        tr("De momento, la gestión de pedidos online solo está disponible para administradores."));
    return;
  }
  DialogWooCommerce dlg(this);
  connect(&dlg, &DialogWooCommerce::pedidoOnlineSolicitadoParaTpv, this,
          &Tienda::abrirPedidoOnlineEnTpv);
  dlg.seleccionarPestanaPedidos();
  dlg.exec();
  comprobarPedidosOnlinePendientes();
}

void Tienda::abrirPedidoOnlineEnTpv(const PedidoOnlineParaTpv &pedido) {
  on_ventasButton_clicked();
  if (!T)
    return;
  connect(T, &Tpv::pedidoOnlineFacturado, this,
          &Tienda::comprobarPedidosOnlinePendientes, Qt::UniqueConnection);
  T->cargarPedidoOnline(pedido);
}

void Tienda::on_pushButtonAlbaranes_clicked() {
  VerFacturas dlg("albaranes", this);
  dlg.exec();
}

void Tienda::on_pushButtonFacturar_clicked() {
  FacturarAlbaranes fa(this);
  fa.exec();
}

void Tienda::on_pushButtonListadoMovimientos_clicked() {
  ListadoSalidas dlg(this);
  dlg.exec();
}

void Tienda::on_pushButtonListadoArqueos_clicked() {
  ListadoArqueos dlg(this);
  dlg.exec();
}

void Tienda::on_pushButtonCaducados_2_clicked() {
  ListadoCaducados dlg(this);
  dlg.exec();
}

void Tienda::on_pushButtonFormatos_clicked() {
  Formatos dlg(this);
  dlg.exec();
}

void Tienda::on_pushButtonInformes_clicked() {
  Directorios dlg(this);
  if (dlg.exec() == QDialog::Accepted || true) {
    cargarLogo();
  }
}

void Tienda::on_pushButtonTiendas_clicked() {
  tiendas dlg(this);
  dlg.exec();
}

void Tienda::refrescarConexiones() {
  // 1. Limpiar etiquetas de conexión previas de forma precisa usando su
  // objectName
  QList<QLabel *> existingLabels =
      ui->statusBar->findChildren<QLabel *>("connLabel");
  for (QLabel *oldLab : existingLabels) {
    ui->statusBar->removeWidget(oldLab);
    oldLab->deleteLater();
  }

  // 2. Obtener la lista completa de tiendas configuradas
  QStringList nombresTiendas = conexiones->lista();
  if (nombresTiendas.isEmpty()) {
      return;
  }

  // Cargar configuración guardada desde el archivo de conexión activo (por usuario o global)
  QString iniPath = Configuracion::rutaIniConexion();
  QSettings settingsUser(Configuracion::rutaIniUsuario(), QSettings::IniFormat);
  if (settingsUser.contains("TiendasRemotas/tiendas_seleccionadas")) {
      iniPath = Configuracion::rutaIniUsuario();
  }
  QSettings settings(iniPath, QSettings::IniFormat);
  bool autoConectar = settings.value("TiendasRemotas/conectar_automatico", false).toBool();
  QStringList tiendasGuardadas = settings.value("TiendasRemotas/tiendas_seleccionadas").toStringList();

  // Comprobar si se mantiene pulsada la tecla Shift al hacer clic
  bool forzarConfig = (QApplication::keyboardModifiers() & Qt::ShiftModifier);

  QStringList tiendasSeleccionadas;

  // Si está activado conectar automático y hay una selección guardada, usarla (salvo que pulsen Shift)
  if (autoConectar && !tiendasGuardadas.isEmpty() && !forzarConfig) {
      for (const QString &t : tiendasGuardadas) {
          if (nombresTiendas.contains(t)) {
              tiendasSeleccionadas << t;
          }
      }
  }

  // Si no se han determinado las tiendas a conectar (primera vez o Shift pulsado), mostrar diálogo (.ui)
  if (tiendasSeleccionadas.isEmpty()) {
      QDialog dlg(this);
      Ui::DialogSeleccionarTiendas uiTiendas;
      uiTiendas.setupUi(&dlg);

      QListWidget *listWidget = uiTiendas.listWidgetTiendas;

      // Agregar tiendas a la lista con casillas de verificación
      for (const QString &nombre : nombresTiendas) {
          QListWidgetItem *item = new QListWidgetItem(nombre, listWidget);
          item->setFlags(item->flags() | Qt::ItemIsUserCheckable);

          // Si había una selección guardada, restaurar su estado; si no, marcar por defecto
          if (!tiendasGuardadas.isEmpty()) {
              item->setCheckState(tiendasGuardadas.contains(nombre) ? Qt::Checked : Qt::Unchecked);
          } else {
              item->setCheckState(Qt::Checked);
          }
      }

      connect(uiTiendas.pushButtonMarcarTodo, &QPushButton::clicked, [listWidget]() {
          for (int i = 0; i < listWidget->count(); ++i) {
              listWidget->item(i)->setCheckState(Qt::Checked);
          }
      });

      connect(uiTiendas.pushButtonDesmarcarTodo, &QPushButton::clicked, [listWidget]() {
          for (int i = 0; i < listWidget->count(); ++i) {
              listWidget->item(i)->setCheckState(Qt::Unchecked);
          }
      });

      uiTiendas.checkBoxAutoConectar->setChecked(autoConectar);

      if (dlg.exec() != QDialog::Accepted) {
          return; // Cancelado por el usuario
      }

      // Filtrar las tiendas seleccionadas
      for (int i = 0; i < listWidget->count(); ++i) {
          QListWidgetItem *item = listWidget->item(i);
          if (item->checkState() == Qt::Checked) {
              tiendasSeleccionadas << item->text();
          }
      }

      if (tiendasSeleccionadas.isEmpty()) {
          QMessageBox::information(this, tr("Conexión"), tr("No has seleccionado ninguna tienda."));
          return;
      }

      // Guardar la nueva configuración en el archivo activo (o en el del usuario si el global no es escribible)
      QString writePath = Configuracion::tieneConexionPorUsuario()
                              ? Configuracion::rutaIniUsuario()
                              : Configuracion::rutaIniGlobal();
      QSettings settingsWrite(writePath, QSettings::IniFormat);
      if (!settingsWrite.isWritable()) {
          writePath = Configuracion::rutaIniUsuario();
      }
      QSettings settingsSave(writePath, QSettings::IniFormat);
      settingsSave.setValue("TiendasRemotas/conectar_automatico",
                            uiTiendas.checkBoxAutoConectar->isChecked());
      settingsSave.setValue("TiendasRemotas/tiendas_seleccionadas", tiendasSeleccionadas);
      settingsSave.sync();
  }

  // Conectar solo a las tiendas seleccionadas
  QStringList estadosConexiones =
      conexiones->crear(tiendasSeleccionadas); // Devuelve pares [nombre, "1" o "0"]

  QStringList conexionesActivas;

  // 3. Crear y configurar las etiquetas correspondientes a las tiendas seleccionadas en la barra de estado
  for (int i = 0; i < tiendasSeleccionadas.length(); i++) {
    QString nombre = tiendasSeleccionadas.at(i);
    QLabel *lab = new QLabel(nombre, this);
    lab->setObjectName("connLabel");

    // Buscar el estado correspondiente en la lista devuelta por crear()
    bool isOnline = false;
    int idx = estadosConexiones.indexOf(nombre);
    if (idx != -1 && idx + 1 < estadosConexiones.length()) {
      isOnline = (estadosConexiones.at(idx + 1) == "1");
    }

    if (isOnline) {
      lab->setStyleSheet(
          "QLabel { background-color: #388e3c; color: white; border-radius: "
          "4px; "
          "padding: 2px 6px; font-weight: bold; margin-right: 4px; }");
      conexionesActivas << nombre;
    } else {
      lab->setStyleSheet(
          "QLabel { background-color: #d32f2f; color: white; border-radius: "
          "4px; "
          "padding: 2px 6px; font-weight: bold; margin-right: 4px; }");
    }

    // Insertar al principio de la barra de estado (lado izquierdo)
    ui->statusBar->insertWidget(i, lab);
    lab->show();
  }

  // 4. Actualizar configuración global
  conf->setNombreConexionesActivas(conexionesActivas);
  conf->setConexionMaster(conexiones->conexionMaster());
}

void Tienda::on_pushButtonConectar_clicked() { refrescarConexiones(); }

/**
 * @brief Comprueba si los vales del mes anterior ya están generados.
 *
 * Si no existen vales para el mes anterior, pide confirmación al usuario
 * y lanza el proceso de generación. Los vales generados en local son
 * propagados a la nube automáticamente por el SyncManager.
 */
void Tienda::on_pushButtonGenerarVales_clicked() {
  // Lanzar el proceso de generación de vales de fidelidad
  GenerarVales *genVales = new GenerarVales(this);
  genVales->exec();
  delete genVales;
}

/******************************************************************************
 * @brief Realiza copia de seguridad de la base de datos
 *
 * 1. Busca directorio guardado previamente
 * 2. Si no existe, pregunta al usuario
 * 3. Genera nombre: {tienda}-{fecha}.sql
 * 4. Ejecuta mysqldump para exportar
 ******************************************************************************/
void Tienda::on_pushButtonCopia_clicked() {
  // Se usa la clave "cseg" que es la que se guarda en la tabla directorios
  QString directorio = base.devolverDirectorio("cseg");

  // Si no hay directorio guardado o el directorio guardado ya no existe en el
  // disco, se pregunta
  if (directorio.isEmpty() || !QDir(directorio).exists()) {
    directorio = QFileDialog::getExistingDirectory(
        this, "Elegir directorio para Copias de Seguridad", QDir::homePath(),
        QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);

    // Si el usuario elige un directorio, lo guardamos para la próxima vez
    if (!directorio.isEmpty()) {
      QMap<QString, QString> m;
      m.insert("cseg", directorio);
      base.guardarDirectorios(conf->getConexionLocal(), m);
    }
  }

  if (directorio.isEmpty()) {
    qDebug()
        << "Copia de seguridad cancelada: no se ha seleccionado directorio.";
    return; // Cancelar si el usuario cierra el diálogo
  }

  qDebug() << directorio;

  QString nombreBackup =
      directorio + "/" + base.nombreConexionLocal() + "-" +
      QDateTime::currentDateTime().toString("yyyy-MM-dd_HH-mm-ss") + ".sql";
  qDebug() << nombreBackup;

  if (base.copiaSeguridad(conf->getConexionLocal(), nombreBackup)) {
    // Si la copia ha sido exitosa, ejecutamos la rotación/limpieza
    limpiarCopiasAntiguas(directorio);
  }
}

void Tienda::cerrarVentanasSesion() {
  auto cerrarYBorrar = [](auto *&ptr) {
    if (ptr) {
      ptr->close();
      delete ptr;
      ptr = nullptr;
    }
  };

  cerrarYBorrar(T);
  cerrarYBorrar(U);
  cerrarYBorrar(A);
  cerrarYBorrar(F);
  cerrarYBorrar(Fab);
  cerrarYBorrar(FPago);
  cerrarYBorrar(Cli);
  cerrarYBorrar(GestPed);
  cerrarYBorrar(m_dialogAsistenteIA);
  cerrarYBorrar(m_dialogNotasFlotante);
  cerrarYBorrar(inventarioDialog);
  cerrarYBorrar(estadisticasDialog);
  cerrarYBorrar(estadisticasAfluenciaDialog);
  cerrarYBorrar(estadisticasTiendasDialog);
  cerrarYBorrar(estadisticasProductosDialog);
  cerrarYBorrar(estadisticasStockMuertoDialog);
  cerrarYBorrar(estadisticasClientesDialog);
  cerrarYBorrar(estadisticasMermasDialog);
  m_recomendacionesActivas.clear();
}

void Tienda::on_pushButtonSesion_clicked() {
  cerrarVentanasSesion();
  conf->setUsuario("");
  conf->setRol(-1);
  permisos(-1); // Bloqueo preventivo de todos los controles
  login();
}

void Tienda::login() {
  Login login(this);
  if (login.exec() != QDialog::Accepted) {
    // Si se cancela o pulsa Escape, bloquear completamente y cerrar la aplicación
    permisos(-1);
    this->close();
    QCoreApplication::quit();
    return;
  }
  usuario->setText(conf->getUsuario());
  // SEC-07: No imprimir usuario/rol en la salida de debug
  permisos(conf->getRol());

  // Actualizar el título de la ventana con la versión y la tienda conectada
  QString nombreTiendaActiva = base.nombreConexionLocal();
  if (nombreTiendaActiva.isEmpty() || nombreTiendaActiva == "DB") {
      nombreTiendaActiva = conf->getConexionLocal();
  }
  setWindowTitle(tr("Tienda v3.0 — %1").arg(nombreTiendaActiva));
  refrescarConexiones();
}

void Tienda::on_pushButtonImpuestos_clicked() {
  impuestos editarImpuestos(this);
  editarImpuestos.exec();
}

void Tienda::resizeEvent(QResizeEvent *event) {
  if (!logoOriginal.isNull()) {
    ui->logo->setPixmap(logoOriginal.scaled(
        ui->logo->size(), Qt::KeepAspectRatio, Qt::SmoothTransformation));
  }
  QMainWindow::resizeEvent(event);
}
bool Tienda::eventFilter(QObject *obj, QEvent *event) {
  // Captura global de teclas para F12 (Asistente IA), Shift+F12 (Notas) y F8 (TPV Ventas)
  if (event->type() == QEvent::KeyPress) {
    QKeyEvent *keyEvent = static_cast<QKeyEvent *>(event);
    if (keyEvent->key() == Qt::Key_F12) {
      if (!conf || conf->getRol() < 0)
        return true;
      if (keyEvent->modifiers() & Qt::ShiftModifier) {
        if (btnNotifNotas && btnNotifNotas->isEnabled())
          onToggleNotasGlobal();
        return true;
      } else {
        if (btnAsistenteIA && btnAsistenteIA->isEnabled())
          onBtnAsistenteIAClicked();
        return true;
      }
    } else if (keyEvent->key() == Qt::Key_F8) {
      // F8: Abrir TPV de ventas solo si hay sesión y permiso activo
      if (conf && conf->getRol() >= 0 && ui->ventasButton &&
          ui->ventasButton->isEnabled()) {
        on_ventasButton_clicked();
      }
      return true;
    }
  }

  if (obj == ui->logo && event->type() == QEvent::Resize) {
    if (!logoOriginal.isNull() && ui->logo->width() > 0) {
      ui->logo->setPixmap(logoOriginal.scaled(
          ui->logo->size(), Qt::KeepAspectRatio, Qt::SmoothTransformation));
    }
  }
  return QMainWindow::eventFilter(obj, event);
}

void Tienda::cargarLogo() {
  QString rutaLogo = base.devolverDirectorio("logo");
  const QString baseDir = Configuracion::rutaDirectorioBase();

  if (!QFile::exists(rutaLogo)) {
    // Try absolute path if it was relative
    rutaLogo = baseDir + "/" + rutaLogo;
  }

  if (rutaLogo.isEmpty() || !QFile::exists(rutaLogo)) {
    // Fallback to default logos if not configured or not found
    rutaLogo = baseDir + "/documentos/logo.png";
    if (!QFile::exists(rutaLogo)) {
      // SEC-12: Usar ruta relativa al directorio base compartido, no ruta absoluta hardcodeada
      rutaLogo = baseDir + "/documentos/logo.jpg";
    }
  }

  if (QFile::exists(rutaLogo)) {
    logoOriginal.load(rutaLogo);
    // Only set the pixmap here if the label already has a valid size.
    // Otherwise, the deferred QTimer or resizeEvent will handle it.
    if (!logoOriginal.isNull() && ui->logo->width() > 0) {
      ui->logo->setPixmap(logoOriginal.scaled(
          ui->logo->size(), Qt::KeepAspectRatio, Qt::SmoothTransformation));
    }
  }
}

void Tienda::on_pushButtonEstadisticas_clicked() {
  if (!estadisticasDialog) {
    estadisticasDialog = new Estadisticas(this);
  }
  estadisticasDialog->exec();
}

void Tienda::on_pushButtonEstadisticasAfluencia_clicked() {
  if (!estadisticasAfluenciaDialog) {
    estadisticasAfluenciaDialog = new DialogEstadisticasAfluencia(this);
  }
  estadisticasAfluenciaDialog->exec();
}

void Tienda::on_pushButtonEstadisticasTiendas_clicked() {
  if (!estadisticasTiendasDialog) {
    estadisticasTiendasDialog = new DialogEstadisticasTiendas(this);
  }
  estadisticasTiendasDialog->exec();
}

void Tienda::on_pushButtonEstadisticasProductos_clicked() {
  if (!estadisticasProductosDialog) {
    estadisticasProductosDialog = new DialogEstadisticasProductos(this);
  }
  estadisticasProductosDialog->exec();
}

void Tienda::on_pushButtonEstadisticasStockMuerto_clicked() {
  if (!estadisticasStockMuertoDialog) {
    estadisticasStockMuertoDialog = new DialogEstadisticasStockMuerto(this);
  }
  estadisticasStockMuertoDialog->exec();
}

void Tienda::on_pushButtonEstadisticasClientes_clicked() {
  if (!estadisticasClientesDialog) {
    estadisticasClientesDialog = new DialogEstadisticasClientes(this);
  }
  estadisticasClientesDialog->exec();
}

void Tienda::on_pushButtonEstadisticasMermas_clicked() {
  if (!estadisticasMermasDialog) {
    estadisticasMermasDialog = new DialogEstadisticasMermas(this);
  }
  estadisticasMermasDialog->exec();
}

void Tienda::on_pushButtonEstadisticasInventario_clicked() {
  if (!inventarioDialog) {
    InfoOrigenEstadisticas origen;
    origen.tipo = TipoOrigenEstadisticas::Local;
    origen.idTienda = conf ? conf->getIdTienda() : 1;
    origen.nombreConexion = conf ? conf->getConexionLocal() : "DB";
    origen.nombreTienda = "Tienda Local";
    inventarioDialog = new DialogInventario(origen, this);
  }
  inventarioDialog->exec();
}

void Tienda::on_pushButtonVentaArticulos_clicked() {
  ListadoVentaArticulos listVentArticulos(this);
  listVentArticulos.exec();
}

void Tienda::on_pushButtonUnificarGlobal_clicked() {
  UnificarProveedores dlg(this);
  dlg.exec();
}

/**
 * @brief Rotación de copias de seguridad.
 * Conserva:
 *  - Todas las copias de los últimos 7 días.
 *  - Una copia por cada sábado para el histórico anterior a 7 días.
 * Borra el resto para ahorrar espacio.
 */
void Tienda::limpiarCopiasAntiguas(const QString &directorio) {
  QDir dir(directorio);
  if (!dir.exists())
    return;

  // Filtramos por prefijo de la tienda y extensión .sql
  QString prefix = base.nombreConexionLocal() + "-";
  QStringList filtros;
  filtros << prefix + "*.sql";

  QFileInfoList lista = dir.entryInfoList(filtros, QDir::Files, QDir::Name);
  QDate hoy = QDate::currentDate();

  qDebug() << "Iniciando limpieza de copias en:" << directorio;

  for (const QFileInfo &info : lista) {
    QString nombre = info.fileName();
    // Extraer fecha del nombre (formato: Tienda-yyyy-MM-dd_...)
    // La fecha empieza justo después del prefijo y ocupa 10 caracteres
    QString strFecha = nombre.mid(prefix.length(), 10);
    QDate fechaCopia = QDate::fromString(strFecha, "yyyy-MM-dd");

    if (!fechaCopia.isValid())
      continue;

    qint64 dias = fechaCopia.daysTo(hoy);

    // 1. Conservar si es de los últimos 7 días
    if (dias <= 7) {
      continue;
    }

    // 2. Conservar si es un sábado (histórico semanal)
    if (fechaCopia.dayOfWeek() == Qt::Saturday) {
      continue;
    }

    // 3. De lo contrario, eliminar
    if (QFile::remove(info.absoluteFilePath())) {
      qDebug() << "Rotación: eliminada copia obsoleta ->" << nombre;
    } else {
      qWarning() << "Rotación: no se pudo eliminar ->" << nombre;
    }
  }
}

void Tienda::onRecomendacionesListas(QList<RecomendacionCaducidad> recomendaciones)
{
    if (!conf || conf->getRol() < 0 || !conf->permisos() ||
        !conf->permisos()->tiene("caducidades")) {
        return;
    }
    m_recomendacionesActivas = recomendaciones;
    btnMonitorCaducidades->setEnabled(true);
    
    if (!m_recomendacionesActivas.isEmpty()) {
        btnMonitorCaducidades->setText(QString("⚠ %1 Avisos (Re-Analizar)").arg(m_recomendacionesActivas.size()));
        DialogRecomendaciones *dialog = new DialogRecomendaciones(nullptr);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        // Si el análisis en 2º plano termina mientras hay un modal abierto, usar ApplicationModal para evitar bloqueo
        dialog->setWindowModality(QApplication::activeModalWidget() ? Qt::ApplicationModal : Qt::NonModal);
        dialog->cargarRecomendaciones(m_recomendacionesActivas);
        dialog->show();
    } else {
        btnMonitorCaducidades->setText("✅ Todo OK (Re-Analizar)");
        QMessageBox::information(this, "Monitor de Caducidades", "No se han encontrado lotes con riesgo de caducidad inminente o merma.");
    }
}

void Tienda::onBtnMonitorCaducidadesClicked() {
    if (!m_recomendacionesActivas.isEmpty()) {
        QMessageBox msgBox(this);
        msgBox.setWindowTitle("Monitor de Caducidades");
        msgBox.setText("Ya hay resultados de un análisis anterior.");
        msgBox.setInformativeText("¿Qué desea hacer?");
        QPushButton *btnVer = msgBox.addButton("Ver Avisos", QMessageBox::ActionRole);
        QPushButton *btnReanalizar = msgBox.addButton("Re-Analizar", QMessageBox::ActionRole);
        msgBox.addButton("Cancelar", QMessageBox::RejectRole);
        
        msgBox.exec();
        
        if (msgBox.clickedButton() == btnVer) {
            DialogRecomendaciones *dialog = new DialogRecomendaciones(nullptr);
            dialog->setAttribute(Qt::WA_DeleteOnClose);
            dialog->setWindowModality(Qt::NonModal);
            dialog->cargarRecomendaciones(m_recomendacionesActivas);
            dialog->show();
            return;
        } else if (msgBox.clickedButton() != btnReanalizar) {
            return; // Cancelar
        }
    }

    btnMonitorCaducidades->setEnabled(false);
    btnMonitorCaducidades->setText("⏳ Analizando en 2º plano...");
    
    m_monitorCaducidades = new MonitorCaducidades(conf->getConexionLocal());
    QThread *monitorThread = new QThread(this);
    m_monitorCaducidades->moveToThread(monitorThread);
    
    // Al arrancar el hilo, lanza la función de análisis
    connect(monitorThread, &QThread::started, m_monitorCaducidades, &MonitorCaducidades::iniciar);
    connect(m_monitorCaducidades, &MonitorCaducidades::analisisCompletado, this, &Tienda::onRecomendacionesListas);
    connect(m_monitorCaducidades, &MonitorCaducidades::errorOcurrido, this, &Tienda::onMonitorCaducidadesError);
    
    // Limpieza
    connect(monitorThread, &QThread::finished, m_monitorCaducidades, &QObject::deleteLater);
    connect(m_monitorCaducidades, &MonitorCaducidades::finished, monitorThread, &QThread::quit);
    connect(monitorThread, &QThread::finished, monitorThread, &QObject::deleteLater);
    
    monitorThread->start();
}

void Tienda::onMonitorCaducidadesError(QString msg) {
    if (!conf || conf->getRol() < 0 || !conf->permisos() ||
        !conf->permisos()->tiene("caducidades")) {
        return;
    }
    btnMonitorCaducidades->setEnabled(true);
    btnMonitorCaducidades->setText("🔍 Analizar Caducidades Inteligente");
    QMessageBox::warning(this, "Monitor de Caducidades", msg);
}

/**
 * @brief Abre el diálogo del Asistente de IA local (Ollama), configurado como ventana flotante superior (no bloqueada por modales).
 */
void Tienda::onBtnAsistenteIAClicked() {
    // Comprobación defensiva para accesos por botón o atajos (F12 / Ctrl+I)
    if (!conf || conf->getRol() < 0 || !conf->permisos() ||
        !conf->permisos()->tiene("asistente_ia")) {
        QMessageBox::warning(this, tr("Permiso denegado"),
                             tr("No tiene permiso para abrir el Asistente IA."));
        return;
    }
    if (!m_dialogAsistenteIA) {
        m_dialogAsistenteIA = new DialogAsistenteIA(nullptr); // Sin parent para que sea ventana independiente de primer nivel
        m_dialogAsistenteIA->setWindowFlags(Qt::Window);
    }
    m_dialogAsistenteIA->show();
    m_dialogAsistenteIA->raise();
    m_dialogAsistenteIA->activateWindow();
}

/**
 * @brief Alterna la visualización de notas: si se pulsa desde otra ventana o modal, abre el panel flotante superior.
 */
void Tienda::onToggleNotasGlobal() {
    QWidget *activeModal = QApplication::activeModalWidget();
    if (activeModal || !this->isActiveWindow()) {
        if (!m_dialogNotasFlotante) {
            m_dialogNotasFlotante = new QDialog(nullptr);
            Ui::DialogNotasFlotante uiNotas;
            uiNotas.setupUi(m_dialogNotasFlotante);
            m_dialogNotasFlotante->setWindowFlags(Qt::Window | Qt::WindowStaysOnTopHint);

            NotasWidget *nw = new NotasWidget(m_dialogNotasFlotante);
            uiNotas.verticalLayoutContenedor->addWidget(nw);

            connect(nw, &NotasWidget::hideRequested, m_dialogNotasFlotante, &QDialog::hide);
            connect(nw, &NotasWidget::pendingCountChanged, this, &Tienda::actualizarNotificacionNotas);

            m_notasWidgetFlotante = nw;
        }

        if (m_dialogNotasFlotante->isVisible()) {
            m_dialogNotasFlotante->hide();
        } else {
            m_notasWidgetFlotante->refrescar();
            // Si se abre sobre una ventana modal activa, fijar ApplicationModal para permitir interacción y cierre
            m_dialogNotasFlotante->setWindowModality(activeModal ? Qt::ApplicationModal : Qt::NonModal);
            m_dialogNotasFlotante->show();
            m_dialogNotasFlotante->raise();
            m_dialogNotasFlotante->activateWindow();
        }
    } else {
        onToggleNotas();
    }
}


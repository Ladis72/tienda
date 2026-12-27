#include "articulos.h"
#include "conexion.h"
#include "familias.h"
#include "graficoventaswidget.h"
#include "historialprecios.h"
#include "imprimirfacturaproveedor.h"
#include "ui_articulos.h"
#include "buscarpornotas.h"

#include "dialoganadirapedido.h"
#include "dialoganadirasalidas.h"
#include "dialogcambiocodigo.h"
#include "dialogcomparararticulos.h"
#include "dialoggenerardescripcionia.h"
#include "dialogenriquecimientomasivo.h"
#include "dialogfotosmasivo.h"
#include "dialogbuscarfotointernet.h"
#include "dialogcambiarproveedor.h"
#include "dialogpromociones.h"
#include "dialogetiquetascatalogo.h"
#include "gestoretiquetascatalogo.h"
#include "syncmanager.h"
#include <QAction>
#include <QApplication>
#include <QBrush>
#include <QClipboard>
#include <QColor>
#include <QDate>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonObject>
#include <QPointer>
#include <QList>
#include <QMap>
#include <QMessageBox>
#include <QMimeData>
#include <QSet>
#include <QSettings>
#include <QSignalBlocker>
#include <QUuid>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QToolBar>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrent>

// Escapa un literal de cadena MySQL para usarlo dentro de un setFilter
// de QSqlTableModel (que no admite parámetros enlazados).
static QString escSQL(const QString &s) {
  QString r = s;
  r.replace("\\", "\\\\");
  r.replace("'", "''");
  return r;
}

// Configura una barra de herramientas de formato enriquecido compartida para
// QTextEdit (Notas y Descripción web), devolviendo las acciones visuales que
// deben deshabilitarse cuando se edita código HTML en bruto.
static QList<QAction *> configurarBarraFormato(QToolBar *tb, QTextEdit *editor,
                                               const bool *modoHtml = nullptr) {
  tb->setIconSize(QSize(16, 16));
  tb->setStyleSheet(
      "QToolBar { background: #fff9f0; border: 1px solid #ffe0b2; "
      "           border-radius: 4px; padding: 2px; spacing: 4px; }"
      "QToolButton { padding: 2px 6px; font-weight: bold; }"
      "QToolButton:checked { background: #ffe0b2; border-radius: 3px; }");

  // Botón Negrita
  QAction *actBold = tb->addAction("B");
  actBold->setCheckable(true);
  actBold->setToolTip(QObject::tr("Negrita (Ctrl+B)"));
  QFont fBold = actBold->font();
  fBold.setBold(true);
  actBold->setFont(fBold);
  QObject::connect(actBold, &QAction::triggered, editor, [editor](bool on) {
    QTextCharFormat fmt;
    fmt.setFontWeight(on ? QFont::Bold : QFont::Normal);
    editor->mergeCurrentCharFormat(fmt);
  });

  // Botón Cursiva
  QAction *actItalic = tb->addAction("I");
  actItalic->setCheckable(true);
  actItalic->setToolTip(QObject::tr("Cursiva (Ctrl+I)"));
  QFont fItalic = actItalic->font();
  fItalic.setItalic(true);
  actItalic->setFont(fItalic);
  QObject::connect(actItalic, &QAction::triggered, editor, [editor](bool on) {
    QTextCharFormat fmt;
    fmt.setFontItalic(on);
    editor->mergeCurrentCharFormat(fmt);
  });

  // Botón Subrayado
  QAction *actUnder = tb->addAction("U");
  actUnder->setCheckable(true);
  actUnder->setToolTip(QObject::tr("Subrayado (Ctrl+U)"));
  QFont fUnder = actUnder->font();
  fUnder.setUnderline(true);
  actUnder->setFont(fUnder);
  QObject::connect(actUnder, &QAction::triggered, editor, [editor](bool on) {
    QTextCharFormat fmt;
    fmt.setFontUnderline(on);
    editor->mergeCurrentCharFormat(fmt);
  });

  tb->addSeparator();

  // Botón: Pegar como texto plano (sin formato)
  QAction *actPastePlain = tb->addAction(QObject::tr("Pegar sin formato"));
  actPastePlain->setToolTip(
      QObject::tr("Pega el texto del portapapeles eliminando todo el formato"));
  QObject::connect(actPastePlain, &QAction::triggered, editor, [editor]() {
    const QMimeData *md = QApplication::clipboard()->mimeData();
    if (md && md->hasText()) {
      editor->insertPlainText(md->text());
    }
  });

  tb->addSeparator();

  // Botón: Limpiar todo el formato de la selección
  QAction *actClearFmt = tb->addAction(QObject::tr("Limpiar formato"));
  actClearFmt->setToolTip(
      QObject::tr("Elimina el formato del texto seleccionado"));
  QObject::connect(actClearFmt, &QAction::triggered, editor, [editor]() {
    QTextCursor cur = editor->textCursor();
    if (cur.hasSelection()) {
      QTextCharFormat fmt;
      fmt.setFontItalic(false);
      fmt.setFontUnderline(false);
      fmt.clearProperty(QTextFormat::ForegroundBrush);
      fmt.clearProperty(QTextFormat::BackgroundBrush);
      fmt.clearProperty(QTextFormat::FontFamily);
      fmt.clearProperty(QTextFormat::FontPointSize);
      cur.mergeCharFormat(fmt);
    }
  });

  // Sincronizar estado de los botones de formato con el cursor actual
  QObject::connect(editor, &QTextEdit::currentCharFormatChanged, tb,
                   [actBold, actItalic, actUnder, modoHtml](
                       const QTextCharFormat &fmt) {
                     if (modoHtml && *modoHtml) return;
                     if (actBold) actBold->setChecked(fmt.fontWeight() >= QFont::Bold);
                     if (actItalic) actItalic->setChecked(fmt.fontItalic());
                     if (actUnder) actUnder->setChecked(fmt.fontUnderline());
                   });

  return {actBold, actItalic, actUnder, actClearFmt};
}

Articulos::Articulos(QWidget *parent) : QDialog(parent), ui(new Ui::Articulos) {
  listaConexionesRemotas = conf->getNombreConexionesActivas();
  qDebug() << "Lista conexiones remotas: ";
  qDebug() << listaConexionesRemotas;
  ui->setupUi(this);

  // Configuración de iconos profesionales para los botones
  ui->pushButtonNuevo->setIcon(
      style()->standardIcon(QStyle::SP_FileDialogNewFolder));
  ui->pushButtonBorrar->setIcon(style()->standardIcon(QStyle::SP_TrashIcon));
  ui->pushButtonModificar->setIcon(
      style()->standardIcon(QStyle::SP_DialogSaveButton));
  ui->pushButtonRefrescar->setIcon(style()->standardIcon(QStyle::SP_ArrowBack));
  ui->pushButtonAnterior->setIcon(style()->standardIcon(QStyle::SP_ArrowLeft));
  ui->pushButtonSiguiente->setIcon(
      style()->standardIcon(QStyle::SP_ArrowRight));
  ui->pushButtonCambiarCodigo->setIcon(
      style()->standardIcon(QStyle::SP_BrowserReload));

  ui->pushButtonCerrar->setIcon(
      style()->standardIcon(QStyle::SP_DialogCloseButton));

  // Iconos para los botones de búsqueda (Familia y Fabricante)
  ui->pushButtonBuscarFamilia->setIcon(
      style()->standardIcon(QStyle::SP_FileDialogContentsView));
  ui->pushButtonBuscarFabricante->setIcon(
      style()->standardIcon(QStyle::SP_FileDialogContentsView));

  ClickableLabel *fotoHR = new ClickableLabel(ui->labelFoto);
  fotoHR->setMinimumSize(200, 200);
  connect(fotoHR, SIGNAL(clicked()), this, SLOT(mostrarFoto()));
  llenarComboFormatos();
  modeloTabla = new QSqlQueryModel(this);
  modeloVentas = new QSqlQueryModel(this);
  modeloCompras = new QSqlQueryModel(this);
  mapper = new QDataWidgetMapper(this);
  mapper->setModel(modeloTabla);
  recargarTabla();

  mapper->setCurrentIndex(0);
  mapper->addMapping(ui->lineEditCod, 0);
  mapper->addMapping(ui->lineEditDesc, 1);
  mapper->addMapping(ui->lineEditPvp, 2);
  mapper->addMapping(ui->lineEditIva, 3);
  mapper->addMapping(ui->lineEditMinimo, 5);
  mapper->addMapping(ui->lineEditMaximo, 6);
  mapper->addMapping(ui->lineEditEncargados, 8);
  mapper->addMapping(ui->lineEditPendientes, 7);
  mapper->addMapping(ui->dateEditUltimaVenta, 9);
  mapper->addMapping(ui->dateEditUltimoPedido, 10);
  mapper->addMapping(ui->lineEditCodFamila, 11);
  mapper->addMapping(ui->lineEditCosto, 12);
  mapper->addMapping(ui->lineEditCodFabricante, 13);
  mapper->addMapping(ui->lineEditFoto, 14);
  // NOTA: textEditNotas (notas HTML) se carga/guarda manualmente en
  //       refrescarBotones() y recogerDatosFormulario() respectivamente.
  //       QDataWidgetMapper no gestiona bien HTML en QTextEdit.
  mapper->addMapping(ui->comboBoxFormato, 16);
  mapper->addMapping(ui->lineEditCantidad, 17);

  // ── Barra de herramientas de formato para las notas ──────────────────────
  // Se inserta dinámicamente encima del QTextEdit usando el layout de la
  // fila 9. QToolBar necesita un QWidget padre; aquí usamos el widget
  // «General».
  QToolBar *tbNotas = new QToolBar(ui->General);
  tbNotas->setObjectName("toolBarNotas");
  configurarBarraFormato(tbNotas, ui->textEditNotas);

  // Insertar la toolbar de formato en la cabecera de notas
  if (ui->horizontalLayoutCabeceraNotas) {
    ui->horizontalLayoutCabeceraNotas->insertWidget(1, tbNotas);
  }

  // ── Barra de herramientas de formato y código HTML para Descripción web ──
  QToolBar *tbDescOnline = new QToolBar(ui->groupBoxOnlineContenido);
  tbDescOnline->setObjectName("toolBarDescOnline");
  m_accionesFormatoDescOnline = configurarBarraFormato(
      tbDescOnline, ui->textEditDescripcionOnline, &m_modoHtmlDescripcionOnline);

  tbDescOnline->addSeparator();
  m_actHtmlDescOnline = tbDescOnline->addAction("HTML");
  m_actHtmlDescOnline->setCheckable(true);
  m_actHtmlDescOnline->setToolTip(
      tr("Alternar entre vista visual y código fuente HTML"));
  connect(m_actHtmlDescOnline, &QAction::toggled, this, [this](bool on) {
    m_modoHtmlDescripcionOnline = on;
    for (QAction *act : m_accionesFormatoDescOnline) {
      if (act) act->setEnabled(!on);
    }
    if (on) {
      // Pasar de vista enriquecida a edición de código fuente HTML
      if (!ui->textEditDescripcionOnline->toPlainText().trimmed().isEmpty()) {
        const QString html = ui->textEditDescripcionOnline->toHtml();
        ui->textEditDescripcionOnline->setPlainText(html);
      }
    } else {
      // Volver de código fuente HTML a vista enriquecida renderizada
      const QString htmlCrudo = ui->textEditDescripcionOnline->toPlainText();
      if (htmlCrudo.trimmed().isEmpty()) {
        ui->textEditDescripcionOnline->clear();
      } else {
        ui->textEditDescripcionOnline->setHtml(htmlCrudo);
      }
    }
  });

  if (ui->horizontalLayoutCabeceraDescOnline) {
    ui->horizontalLayoutCabeceraDescOnline->addWidget(tbDescOnline);
  }

  // Conexiones de la pestaña Tienda Online (WooCommerce)
  connect(ui->doubleSpinBoxPrecioOnline,
          QOverload<double>::of(&QDoubleSpinBox::valueChanged), this,
          [this](double) { actualizarPrecioFinalOnline(); });
  connect(ui->doubleSpinBoxDescuentoOnline,
          QOverload<double>::of(&QDoubleSpinBox::valueChanged), this,
          [this](double) { actualizarPrecioFinalOnline(); });
  connect(ui->lineEditPvp, &QLineEdit::textChanged, this,
          [this](const QString &) { actualizarPrecioFinalOnline(); });
  connect(ui->checkBoxProgramarOferta, &QCheckBox::toggled, this,
          [this](bool activo) {
            ui->dateEditInicioOferta->setEnabled(activo);
            ui->dateEditFinOferta->setEnabled(activo);
            if (activo &&
                ui->dateEditFinOferta->date() <
                    ui->dateEditInicioOferta->date()) {
              QDate hoy = QDate::currentDate();
              ui->dateEditInicioOferta->setDate(hoy);
              ui->dateEditFinOferta->setDate(hoy.addDays(7));
            }
          });

  if (mapper) {
    mapper->toFirst();
    refrescarBotones(mapper->currentIndex());
  }

  ui->lineEditCod->installEventFilter(this);
  borrarFormulario();

  // Aplicar preferencia de carga automática de stock remoto (por defecto activada)
  QSettings settingsArticulos(
      Configuracion::rutaIniLectura("Articulos/cargarRemotoDefecto"),
      QSettings::IniFormat);
  settingsArticulos.beginGroup("Articulos");
  const bool cargarRemotoDefecto =
      settingsArticulos.value("cargarRemotoDefecto", true).toBool();
  settingsArticulos.endGroup();

  remoto = cargarRemotoDefecto;
  if (ui->checkBoxRemoto) {
    QSignalBlocker blocker(ui->checkBoxRemoto);
    ui->checkBoxRemoto->setChecked(cargarRemotoDefecto);
  }

  ui->lineEditCod->setFocus();
  graficoVentas = new GraficoVentasWidget(this);
  ui->layOutVentas->addWidget(graficoVentas);

  aplicarPermisos();
}

Articulos::~Articulos() {
  // 1. Desconectar el filtro de eventos de lineEditCod para que no procese eventos durante la destrucción
  if (ui && ui->lineEditCod) {
    ui->lineEditCod->removeEventFilter(this);
  }

  // 2. Desconectar señales de notas y descripción web para evitar llamadas sobre objetos liberados
  if (ui && ui->textEditNotas) {
    ui->textEditNotas->disconnect();
  }
  if (ui && ui->textEditDescripcionOnline) {
    ui->textEditDescripcionOnline->disconnect();
  }

  // 3. Desvincular de forma segura los modelos de las vistas antes de que los modelos o la UI sean destruidos
  if (ui && ui->tableViewCompras) {
    ui->tableViewCompras->setModel(nullptr);
  }
  if (ui && ui->tableViewVentas) {
    ui->tableViewVentas->setModel(nullptr);
  }
  if (ui && ui->tableViewAux) {
    ui->tableViewAux->setModel(nullptr);
  }
  if (mapper) {
    mapper->setModel(nullptr);
    mapper->clearMapping();
    delete mapper;
    mapper = nullptr;
  }

  // 4. Liberar modelos dinámicos de forma ordenada
  if (modeloTabla) {
    delete modeloTabla;
    modeloTabla = nullptr;
  }
  if (modeloVentas) {
    delete modeloVentas;
    modeloVentas = nullptr;
  }
  if (modeloCompras) {
    delete modeloCompras;
    modeloCompras = nullptr;
  }
  if (modeloAux) {
    delete modeloAux;
    modeloAux = nullptr;
  }

  // 5. Destruir la interfaz de usuario
  delete ui;
  ui = nullptr;
}

/**
 * @brief Carga y visualiza directamente la ficha del artículo correspondiente al código indicado.
 * @param codigo Código principal o auxiliar/EAN del artículo a visualizar.
 */
void Articulos::cargarArticuloPorCodigo(const QString &codigo) {
  if (codigo.trimmed().isEmpty()) return;
  ui->lineEditCod->setText(codigo.trimmed());
  on_lineEditCod_returnPressed();
}

/**
 * @brief Aplica las restricciones de permisos a los botones del formulario de artículos.
 */
void Articulos::aplicarPermisos() {
  if (!conf || !conf->permisos())
    return;

  ui->pushButtonNuevo->setEnabled(conf->permisos()->tiene("articulos.crear"));
  ui->pushButtonModificar->setEnabled(conf->permisos()->tiene("articulos.modificar"));
  ui->pushButtonBorrar->setEnabled(conf->permisos()->tiene("articulos.borrar"));
  ui->pushButtonCambiarCodigo->setEnabled(conf->permisos()->tiene("articulos.cambiar_codigo"));
  ui->pushButtonHistorialPrecios->setEnabled(conf->permisos()->tiene("articulos.historial_precios"));
  ui->pushButtonTrazabilidad->setEnabled(conf->permisos()->tiene("articulos.trazabilidad"));
  ui->pushButtonPonerFoto->setEnabled(conf->permisos()->tiene("articulos.modificar"));
  ui->pushButtonBuscarFotoInternet->setEnabled(conf->permisos()->tiene("articulos.modificar"));
  ui->pushButtonBorrarFoto->setEnabled(conf->permisos()->tiene("articulos.modificar"));
  ui->pushButtonGenerarDescripcionIA->setEnabled(
      conf->permisos()->tiene("articulos.modificar") || conf->permisos()->tiene("articulos.crear"));
  ui->pushButtonCatalogadorLote->setEnabled(conf->permisos()->tiene("articulos.catalogador_ia"));
  ui->pushButtonFotosLote->setEnabled(conf->permisos()->tiene("articulos.fotos_masivo"));
  ui->pushButtonEtiqueta->setEnabled(conf->permisos()->tiene("etiquetas"));
  ui->pushButtonAnadir->setEnabled(conf->permisos()->tiene("articulos.modificar"));
  ui->pushButtonEliminar->setEnabled(conf->permisos()->tiene("articulos.modificar"));
  ui->pushButtonAnadirAPedido->setEnabled(
      conf->permisos()->tiene("pedidos.crear") || conf->permisos()->tiene("pedidos.modificar"));
  ui->pushButtonAnadirASalidas->setEnabled(conf->permisos()->tiene("salidas.crear"));
  ui->pushButtonVerFactura->setEnabled(
      conf->permisos()->tiene("facturas") || conf->permisos()->tiene("albaranes"));
  ui->pushButtonCambiarProveedor->setEnabled(conf->permisos()->tiene("facturas.editar"));

  // Pestaña Tienda Online (WooCommerce): reservada a quienes tengan permiso tienda_online
  const bool tieneOnline = conf->permisos()->tiene("tienda_online");
  const bool tieneCoste = conf->permisos()->tiene("articulos.coste");
  const int idxOnline = ui->tabWidget->indexOf(ui->tabTiendaOnline);
  if (idxOnline >= 0) {
    ui->tabWidget->setTabVisible(idxOnline, tieneOnline);
    ui->tabWidget->setTabEnabled(idxOnline, tieneOnline);
  }
  ui->tabTiendaOnline->setEnabled(tieneOnline);
  ui->pushButtonPublicarWooCommerce->setEnabled(tieneOnline);

  // Último precio de compra y margen en la pestaña online: solo visibles con permiso articulos.coste
  ui->labelUltimoCosteOnlineTitulo->setVisible(tieneCoste);
  ui->labelUltimoCosteOnline->setVisible(tieneCoste);
  ui->labelMargenOnlineTitulo->setVisible(tieneCoste);
  ui->labelMargenOnline->setVisible(tieneCoste);

  // Pestaña Promociones y Packs: gestión de promociones solo con permiso "promociones"
  const bool tienePromos = conf->permisos()->tiene("promociones");
  const bool puedeEditarPack =
      conf->permisos()->tiene("articulos.modificar") || tienePromos;
  ui->pushButtonNuevaPromoArt->setEnabled(tienePromos);
  ui->pushButtonGestionarPromoArt->setEnabled(tienePromos);
  ui->pushButtonQuitarPromoArt->setEnabled(tienePromos);
  ui->checkBoxEsPack->setEnabled(puedeEditarPack);
  ui->pushButtonAnadirCompPack->setEnabled(puedeEditarPack);
  ui->pushButtonEditarCantPack->setEnabled(puedeEditarPack);
  ui->pushButtonQuitarCompPack->setEnabled(puedeEditarPack);
  // Ocultar columnas de coste en componentes del pack si el rol no puede ver costes
  ui->tableWidgetComponentesPack->setColumnHidden(5, !tieneCoste);
  ui->tableWidgetComponentesPack->setColumnHidden(6, !tieneCoste);
}

void Articulos::refrescarBotones(int i) {
  ui->pushButtonAnterior->setEnabled(i > 0);
  ui->pushButtonSiguiente->setEnabled(i < modeloTabla->rowCount() - 1);
  ui->pushButtonCambiarCodigo->setEnabled(false);

  QString nombreFoto = ui->lineEditFoto->text().trimmed();
  if (nombreFoto.isEmpty() && modeloTabla && i >= 0 && i < modeloTabla->rowCount()) {
    nombreFoto = modeloTabla->record(i).value("foto").toString().trimmed();
    if (!nombreFoto.isEmpty()) {
      ui->lineEditFoto->setText(nombreFoto);
    }
  }

  QString fichero = base.resolverRutaImagen(nombreFoto);
  QImage foto(fichero);
  if (foto.isNull()) {
    if (!nombreFoto.isEmpty()) {
      qDebug() << "Error cargando imagen:" << fichero << "(foto en BD:" << nombreFoto << ")";
    }
    ui->labelFoto->clear();
  } else {
    QPixmap imagen = QPixmap::fromImage(foto);
    QPixmap imagenAjustada = imagen.scaled(200, 200, Qt::KeepAspectRatio);
    ui->labelFoto->setPixmap(imagenAjustada);
  }

  // ── Cargar notas como HTML en el editor de texto enriquecido ─────────────
  // El campo notas se lee directamente del modelo para esta fila.
  // Como el mapper ya no gestiona textEditNotas, lo hacemos aquí manualmente.
  int filaActual = mapper ? mapper->currentIndex() : -1;
  if (filaActual >= 0 && modeloTabla && filaActual < modeloTabla->rowCount()) {
    QString notasRaw =
        modeloTabla->record(filaActual).value("notas").toString();
    // Si el contenido parece HTML (empieza con '<'), cargarlo como tal;
    // de lo contrario tratarlo como texto plano para retrocompatibilidad.
    if (notasRaw.trimmed().startsWith('<')) {
      ui->textEditNotas->setHtml(notasRaw);
    } else {
      ui->textEditNotas->setPlainText(notasRaw);
    }

    // Cargar datos específicos de tienda online (WooCommerce)
    cargarDatosOnlineEnFormulario(
        baseDatos::extraerDatosOnline(modeloTabla->record(filaActual)));

    // Si la descripción web está vacía, rellenarla automáticamente conservando el formato HTML de Notas
    if (ui->textEditDescripcionOnline->toPlainText().trimmed().isEmpty() &&
        !ui->textEditNotas->toPlainText().trimmed().isEmpty()) {
      ui->textEditDescripcionOnline->setHtml(ui->textEditNotas->toHtml());
    }
  }
  actualizarUltimoCosteCompraOnline();
  actualizarPrecioFinalOnline();

  // Buscar excepción de precio local para mostrarla en el formulario
  QSqlRecord registroConOverride = base.consulta_producto(
      conf->getConexionCommon(), ui->lineEditCod->text());
  if (!registroConOverride.isEmpty()) {
    ui->lineEditPvp->setText(registroConOverride.value("pvp").toString());
  }

  ui->labelNombreProducto->setText(ui->lineEditDesc->text());
  ui->labelPrecioGrande->setText(ui->lineEditPvp->text() + " €");
  ui->lineEditStock->setText(base.sumarStockArticulo(ui->lineEditCod->text(),
                                                     conf->getConexionLocal()));

  double sumEntrada = 0.0;
  double sumSalida = 0.0;
  double sumPedido = 0.0;
  QString codArticulo = ui->lineEditCod->text();

  QSqlQuery qEntrada(QSqlDatabase::database(conf->getConexionLocal()));
  qEntrada.prepare("SELECT sum(cantidad) FROM entradaGenero_tmp WHERE cod = ?");
  qEntrada.bindValue(0, codArticulo);
  if (qEntrada.exec() && qEntrada.next())
    sumEntrada = qEntrada.value(0).toDouble();

  QSqlQuery qSalida(QSqlDatabase::database(conf->getConexionLocal()));
  qSalida.prepare("SELECT sum(cantidad) FROM salidaGenero_tmp WHERE cod = ?");
  qSalida.bindValue(0, codArticulo);
  if (qSalida.exec() && qSalida.next())
    sumSalida = qSalida.value(0).toDouble();

  QSqlQuery qPedido(QSqlDatabase::database(conf->getConexionLocal()));
  qPedido.prepare("SELECT sum(cantidad + bonificacion) FROM lineaspedido_tmp "
                  "WHERE cod = ?");
  qPedido.bindValue(0, codArticulo);
  if (qPedido.exec() && qPedido.next())
    sumPedido = qPedido.value(0).toDouble();

  QStringList resumenTmp;
  if (sumEntrada > 0)
    resumenTmp << QString("E: %1").arg(sumEntrada);
  if (sumSalida > 0)
    resumenTmp << QString("S: %1").arg(sumSalida);
  if (sumPedido > 0)
    resumenTmp << QString("P: %1").arg(sumPedido);

  if (!resumenTmp.isEmpty()) {
    ui->lineEditPendientes->setText(resumenTmp.join(" | "));
    // Cambiar color según lo que haya (usamos ámbar si hay mezcla, o colores
    // específicos si solo hay uno)
    if (resumenTmp.size() > 1) {
      ui->lineEditPendientes->setStyleSheet("color: #d97706;"); // Naranja/Ámbar
    } else if (sumEntrada > 0 || sumPedido > 0) {
      ui->lineEditPendientes->setStyleSheet("color: green;");
    } else {
      ui->lineEditPendientes->setStyleSheet("color: red;");
    }
  } else {
    ui->lineEditPendientes->setText("0");
    ui->lineEditPendientes->setStyleSheet("");
  }

  // AÑADIDO: Lógica de encargados
  QSqlQuery qEncargos(QSqlDatabase::database(conf->getConexionLocal()));
  qEncargos.prepare("SELECT sum(cantidad) FROM encargos WHERE cod_articulo = ? "
                    "AND estado IN ('Pendiente', 'Recibido')");
  qEncargos.bindValue(0, codArticulo);
  double sumEncargos = 0.0;
  if (qEncargos.exec() && qEncargos.next())
    sumEncargos = qEncargos.value(0).toDouble();
  ui->lineEditEncargados->setText(QString::number(sumEncargos));
  if (sumEncargos > 0) {
    ui->lineEditEncargados->setStyleSheet(
        "color: #1976D2; font-weight: bold;"); // Azul destacado
  } else {
    ui->lineEditEncargados->setStyleSheet("");
  }

  cargarVentas();
  cargarCompras();
  cargarCodAux();
  cargarPromocionesArticulo();
  cargarEtiquetasArticulo();
  cargarComponentesPack();

  ui->treeWidgetStockTiendas->clear();
  ui->treeWidgetStockTiendas->setColumnCount(3);
  ui->treeWidgetStockTiendas->setHeaderLabels(
      QStringList() << "Tienda" << "Stock" << "Pendiente");

  // Ajustar columnas para visión completa
  ui->treeWidgetStockTiendas->header()->setSectionResizeMode(
      0, QHeaderView::ResizeToContents);
  ui->treeWidgetStockTiendas->header()->setSectionResizeMode(
      1, QHeaderView::ResizeToContents);
  ui->treeWidgetStockTiendas->header()->setSectionResizeMode(
      2, QHeaderView::Stretch);

  // Solo llenamos la tabla si el usuario solicita ver el stock remoto.
  // La información local ya está presente en los lineEdits superiores.
  if (ui->checkBoxRemoto->isChecked()) {
    llenarStockRemoto(ui->lineEditCod->text());
  }
  qDebug() << listaConexionesRemotas;
}

QStringList Articulos::recogerDatosFormulario() {
  QStringList listaDatosFormulario;
  listaDatosFormulario.clear();
  listaDatosFormulario.append(ui->lineEditCod->text());
  listaDatosFormulario.append(ui->lineEditDesc->text());
  listaDatosFormulario.append(ui->lineEditPvp->text());
  listaDatosFormulario.append(ui->lineEditIva->text());
  if (ui->lineEditStock->text().isEmpty()) {
    listaDatosFormulario.append("0");
  } else {
    listaDatosFormulario.append(ui->lineEditStock->text());
  }
  if (ui->lineEditMinimo->text().isEmpty()) {
    listaDatosFormulario.append("0");
  } else {
    listaDatosFormulario.append(ui->lineEditMinimo->text());
  }
  if (ui->lineEditMaximo->text().isEmpty()) {
    listaDatosFormulario.append("0");
  } else {
    listaDatosFormulario.append(ui->lineEditMaximo->text());
  }
  if (ui->lineEditPendientes->text().isEmpty()) {
    listaDatosFormulario.append("0");
  } else {
    listaDatosFormulario.append(ui->lineEditPendientes->text());
  }
  if (ui->lineEditEncargados->text().isEmpty()) {
    listaDatosFormulario.append("0");
  } else {
    listaDatosFormulario.append(ui->lineEditEncargados->text());
  }
  listaDatosFormulario.append(
      ui->dateEditUltimaVenta->date().toString("yyyy-MM-dd"));
  listaDatosFormulario.append(
      ui->dateEditUltimoPedido->date().toString("yyyy-MM-dd"));
  if (ui->lineEditCodFamila->text().isEmpty()) {
    listaDatosFormulario.append("0");
  } else {
    listaDatosFormulario.append(ui->lineEditCodFamila->text());
  }
  listaDatosFormulario.append(ui->lineEditCosto->text());
  if (ui->lineEditCodFabricante->text().isEmpty()) {
    listaDatosFormulario.append("0");
  } else {
    listaDatosFormulario.append(ui->lineEditCodFabricante->text());
  }
  // Si no tiene foto asignada (o tiene el antiguo marcador por defecto 'imagenes/1.jpg'),
  // guardar cadena vacía "" para que el buscador masivo de fotos pueda identificarlo como artículo sin imagen.
  QString fotoForm = ui->lineEditFoto->text().trimmed();
  if (fotoForm.isEmpty() || fotoForm == "imagenes/1.jpg" || fotoForm == "1.jpg") {
    listaDatosFormulario.append("");
  } else {
    listaDatosFormulario.append(fotoForm);
  }
  // Guardar las notas como HTML si tienen formato, o como texto plano si están
  // vacías. Esto garantiza retrocompatibilidad con registros que ya tenían
  // texto plano en la BD.
  QString notasHtml = ui->textEditNotas->toHtml();
  QString notasPlain = ui->textEditNotas->toPlainText().trimmed();
  if (notasPlain.isEmpty()) {
    listaDatosFormulario.append(""); // Campo vacío → guardar vacío
  } else {
    listaDatosFormulario.append(notasHtml); // Guardar HTML completo
  }
  listaDatosFormulario.append(ui->comboBoxFormato->currentText());
  if (ui->lineEditCantidad->text().isEmpty()) {
    listaDatosFormulario.append(nullptr);
  } else {
    listaDatosFormulario.append(ui->lineEditCantidad->text());
  }

  return listaDatosFormulario;
}

DatosOnlineArticulo Articulos::recogerDatosOnlineFormulario() const {
  DatosOnlineArticulo d;
  d.disponibleOnline = ui->checkBoxDisponibleOnline->isChecked();
  d.destacadoOnline = ui->checkBoxDestacadoOnline->isChecked();
  d.permitirSinStock = ui->checkBoxPermitirSinStock->isChecked();
  d.precioOnline = ui->doubleSpinBoxPrecioOnline->value();
  d.descuentoOnline = ui->doubleSpinBoxDescuentoOnline->value();
  d.pesoGramos = ui->spinBoxPesoGramos->value();
  d.stockMinimoOnline = ui->spinBoxStockMinimoOnline->value();
  d.soloRecogidaTienda = ui->checkBoxSoloRecogidaTienda->isChecked();
  d.envioFrio = ui->checkBoxEnvioFrio->isChecked();
  d.nombreOnline = ui->lineEditNombreOnline->text().trimmed();
  const bool notasTieneTexto = !ui->textEditNotas->toPlainText().trimmed().isEmpty();
  if (m_modoHtmlDescripcionOnline) {
    // En modo código HTML el usuario edita etiquetas directamente en texto plano
    const QString raw = ui->textEditDescripcionOnline->toPlainText().trimmed();
    if (!raw.isEmpty()) {
      d.descripcionOnline = raw;
    } else if (notasTieneTexto) {
      d.descripcionOnline = ui->textEditNotas->toHtml();
    }
  } else {
    // En modo visual conservar el HTML generado por QTextEdit
    if (!ui->textEditDescripcionOnline->toPlainText().trimmed().isEmpty()) {
      d.descripcionOnline = ui->textEditDescripcionOnline->toHtml();
    } else if (notasTieneTexto) {
      d.descripcionOnline = ui->textEditNotas->toHtml();
    }
  }

  // Solo guardar fechas de oferta si el usuario activó la programación
  if (ui->checkBoxProgramarOferta->isChecked()) {
    d.fechaInicioOferta =
        ui->dateEditInicioOferta->date().toString("yyyy-MM-dd");
    d.fechaFinOferta = ui->dateEditFinOferta->date().toString("yyyy-MM-dd");
  }
  d.wcProductId = m_wcProductIdActual;
  d.wcMediaId = m_wcMediaIdActual;
  d.wcMediaHash = m_wcMediaHashActual;
  return d;
}

void Articulos::cargarDatosOnlineEnFormulario(
    const DatosOnlineArticulo &online) {
  ui->checkBoxDisponibleOnline->setChecked(online.disponibleOnline);
  ui->checkBoxDestacadoOnline->setChecked(online.destacadoOnline);
  ui->checkBoxPermitirSinStock->setChecked(online.permitirSinStock);
  if (ui->checkBoxRegenerarFichaWeb) {
    ui->checkBoxRegenerarFichaWeb->setChecked(false);
  }
  ui->doubleSpinBoxPrecioOnline->setValue(online.precioOnline);
  ui->doubleSpinBoxDescuentoOnline->setValue(online.descuentoOnline);
  ui->spinBoxPesoGramos->setValue(online.pesoGramos);
  ui->spinBoxStockMinimoOnline->setValue(online.stockMinimoOnline);
  ui->checkBoxSoloRecogidaTienda->setChecked(online.soloRecogidaTienda);
  ui->checkBoxEnvioFrio->setChecked(online.envioFrio);
  ui->lineEditNombreOnline->setText(online.nombreOnline);
  m_wcProductIdActual = online.wcProductId;
  m_wcMediaIdActual = online.wcMediaId;
  m_wcMediaHashActual = online.wcMediaHash;
  if (ui->labelEstadoWcArticulo) {
    if (online.wcProductId > 0) {
      ui->labelEstadoWcArticulo->setText(
          online.wcMediaId > 0
              ? tr("Enlazado en WooCommerce (ID #%1 · Foto #%2)")
                    .arg(online.wcProductId)
                    .arg(online.wcMediaId)
              : tr("Enlazado en WooCommerce (ID #%1 · Sin foto enlazada)")
                    .arg(online.wcProductId));
    } else {
      ui->labelEstadoWcArticulo->setText(tr("Sin enlazar en WooCommerce"));
    }
  }

  // Asegurar vuelta a vista visual al cargar o limpiar un artículo
  if (m_modoHtmlDescripcionOnline) {
    m_modoHtmlDescripcionOnline = false;
    if (m_actHtmlDescOnline) {
      QSignalBlocker blocker(m_actHtmlDescOnline);
      m_actHtmlDescOnline->setChecked(false);
    }
    for (QAction *act : m_accionesFormatoDescOnline) {
      if (act) act->setEnabled(true);
    }
  }

  // Cargar HTML si empieza por etiqueta '<', o texto plano para retrocompatibilidad
  if (online.descripcionOnline.trimmed().isEmpty()) {
    ui->textEditDescripcionOnline->clear();
  } else if (online.descripcionOnline.trimmed().startsWith('<')) {
    ui->textEditDescripcionOnline->setHtml(online.descripcionOnline);
  } else {
    ui->textEditDescripcionOnline->setPlainText(online.descripcionOnline);
  }

  QDate inicio = QDate::fromString(online.fechaInicioOferta, "yyyy-MM-dd");
  QDate fin = QDate::fromString(online.fechaFinOferta, "yyyy-MM-dd");
  bool tieneOfertaProgramada = inicio.isValid() && fin.isValid();

  ui->checkBoxProgramarOferta->setChecked(tieneOfertaProgramada);
  ui->dateEditInicioOferta->setEnabled(tieneOfertaProgramada);
  ui->dateEditFinOferta->setEnabled(tieneOfertaProgramada);
  if (tieneOfertaProgramada) {
    ui->dateEditInicioOferta->setDate(inicio);
    ui->dateEditFinOferta->setDate(fin);
  } else {
    QDate hoy = QDate::currentDate();
    ui->dateEditInicioOferta->setDate(hoy);
    ui->dateEditFinOferta->setDate(hoy.addDays(7));
  }
  actualizarPrecioFinalOnline();
}

void Articulos::actualizarPrecioFinalOnline() {
  // Aceptar coma o punto decimal en el PVP de tienda (TPV)
  QString pvpStr = ui->lineEditPvp->text().trimmed();
  pvpStr.replace(',', '.');
  const double pvpTpv = pvpStr.toDouble();

  double precioBase = ui->doubleSpinBoxPrecioOnline->value();
  if (precioBase <= 0.0) {
    precioBase = pvpTpv;
  }
  const double descuento = ui->doubleSpinBoxDescuentoOnline->value();
  double precioFinal = precioBase * (1.0 - (descuento / 100.0));
  if (precioFinal < 0.0)
    precioFinal = 0.0;

  // Comparar el precio base web (antes de descuento) con el PVP del TPV
  // redondeado a céntimos para que el color coincida con los valores mostrados
  const qint64 centsBaseWeb = qRound64(precioBase * 100.0);
  const qint64 centsTpv = qRound64(pvpTpv * 100.0);
  QString colorPrecioBaseWeb;
  QString tooltipComparativa;
  const QString avisoCero =
      tr("Dejar a 0 para utilizar el PVP habitual de la tienda.");
  if (centsBaseWeb > centsTpv) {
    // Verde: precio web base mayor que el PVP del TPV
    colorPrecioBaseWeb = QStringLiteral("#1b5e20");
    tooltipComparativa =
        tr("Precio web mayor que el PVP del TPV (%1 €).\n%2")
            .arg(pvpTpv, 0, 'f', 2)
            .arg(avisoCero);
  } else if (centsBaseWeb < centsTpv) {
    // Rojo: precio web base menor que el PVP del TPV
    colorPrecioBaseWeb = QStringLiteral("#c62828");
    tooltipComparativa =
        tr("Precio web menor que el PVP del TPV (%1 €).\n%2")
            .arg(pvpTpv, 0, 'f', 2)
            .arg(avisoCero);
  } else {
    // Gris oscuro neutro: precio web base igual al PVP del TPV
    colorPrecioBaseWeb = QStringLiteral("#263238");
    tooltipComparativa =
        tr("Precio web igual al PVP del TPV (%1 €).\n%2")
            .arg(pvpTpv, 0, 'f', 2)
            .arg(avisoCero);
  }
  ui->doubleSpinBoxPrecioOnline->setStyleSheet(
      QString("color: %1;").arg(colorPrecioBaseWeb));
  ui->doubleSpinBoxPrecioOnline->setToolTip(tooltipComparativa);

  ui->labelPrecioFinalOnline->setText(
      QString("%1 €").arg(precioFinal, 0, 'f', 2));
  refrescarEtiquetaUltimoCosteOnline(precioFinal);
}

/**
 * @brief Consulta la última compra del artículo (local y nube) y calcula el coste unitario exacto
 *        incluyendo descuento de línea, descuento de pedido, bonificación (si aplica) e IVA.
 */
void Articulos::actualizarUltimoCosteCompraOnline() {
  m_ultimoCosteCompraOnline = -1.0;
  m_tooltipUltimoCosteOnline.clear();

  if (!conf || !conf->permisos() || !conf->permisos()->tiene("articulos.coste"))
    return;

  const QString cod = ui->lineEditCod->text().trimmed();
  if (cod.isEmpty())
    return;

  struct CompraInfo {
    bool valido = false;
    QString fecha; // Formato obligatorio "yyyy-MM-dd"
    QString origen;
    double costo = 0.0;
    double dtoLinea = 0.0;
    double dtoPedido = 0.0;
    double tipoIva = 0.0;
    double cantidad = 0.0;
    double bonificacion = 0.0;
  };

  auto leerUltimaCompra = [&cod](const QSqlDatabase &db,
                                 const QString &sql,
                                 const QString &origen) -> CompraInfo {
    CompraInfo info;
    if (!db.isValid() || !db.isOpen())
      return info;
    QSqlQuery q(db);
    q.prepare(sql);
    q.addBindValue(cod);
    if (q.exec() && q.next()) {
      info.valido = true;
      info.fecha = q.value(0).toString();
      info.origen = origen;
      info.costo = q.value(1).toDouble();
      info.dtoLinea = q.value(2).toDouble();
      info.dtoPedido = q.value(3).toDouble();
      info.tipoIva = q.value(4).toDouble();
      info.cantidad = q.value(5).toDouble();
      info.bonificacion = q.value(6).toDouble();
    }
    return info;
  };

  const QString sqlLocal = QStringLiteral(
      "SELECT DATE_FORMAT(p.fechaPedido, '%Y-%m-%d') AS fecha, "
      "lp.costo, COALESCE(lp.descuento1, 0) AS dtoLinea, "
      "COALESCE(p.descuento, 0) AS dtoPedido, "
      "COALESCE(lp.tipoIva, 0) AS tipoIva, "
      "COALESCE(lp.cantidad, 0) AS cantidad, "
      "COALESCE(lp.bonificacion, 0) AS bonificacion "
      "FROM lineaspedido lp "
      "JOIN pedidos p ON lp.nDocumento = p.npedido "
      "AND (lp.idProveedor = p.idProveedor OR lp.idProveedor IS NULL OR lp.idProveedor = 0) "
      "WHERE lp.cod = ? "
      "ORDER BY (lp.idProveedor = p.idProveedor) DESC, p.fechaPedido DESC, lp.id DESC "
      "LIMIT 1");

  const CompraInfo local = leerUltimaCompra(
      QSqlDatabase::database(conf->getConexionLocal()), sqlLocal, tr("Local"));

  CompraInfo nube;
  if (QSqlDatabase::contains(SyncManager::CONEXION_NUBE)) {
    const QSqlDatabase dbNube =
        QSqlDatabase::database(SyncManager::CONEXION_NUBE);
    if (dbNube.isOpen()) {
      const QString sqlNube = QStringLiteral(
          "SELECT DATE_FORMAT(p.fechaPedido, '%Y-%m-%d') AS fecha, "
          "lp.costo, COALESCE(lp.descuento1, 0) AS dtoLinea, "
          "COALESCE(p.descuento, 0) AS dtoPedido, "
          "COALESCE(lp.tipoIva, 0) AS tipoIva, "
          "COALESCE(lp.cantidad, 0) AS cantidad, "
          "COALESCE(lp.bonificacion, 0) AS bonificacion "
          "FROM lineaspedido_nube lp "
          "JOIN pedidos_nube p ON lp.nDocumento = p.npedido AND lp.id_tienda = p.id_tienda "
          "AND (lp.idProveedor = p.idProveedor OR lp.idProveedor IS NULL OR lp.idProveedor = 0) "
          "WHERE lp.cod = ? "
          "ORDER BY (lp.idProveedor = p.idProveedor) DESC, p.fechaPedido DESC, lp.id_local DESC "
          "LIMIT 1");
      nube = leerUltimaCompra(dbNube, sqlNube, tr("Nube"));
    }
  }

  // Elegir la compra más reciente; en empate de fecha priorizar la BD local
  CompraInfo elegida;
  if (local.valido && nube.valido) {
    elegida = (nube.fecha > local.fecha) ? nube : local;
  } else if (local.valido) {
    elegida = local;
  } else if (nube.valido) {
    elegida = nube;
  }

  if (!elegida.valido)
    return;

  // Fallback al IVA de la ficha del artículo si la línea de compra no tuviera tipoIva (> 0)
  double ivaPct = elegida.tipoIva;
  if (ivaPct <= 0.0) {
    QString ivaStr = ui->lineEditIva->text().trimmed();
    ivaStr.replace(',', '.');
    ivaPct = ivaStr.toDouble();
  }

  double baseNeta = elegida.costo *
                    (1.0 - elegida.dtoLinea / 100.0) *
                    (1.0 - elegida.dtoPedido / 100.0);
  if (elegida.cantidad > 0.0 && elegida.bonificacion > 0.0) {
    // Repartir el importe pagado entre unidades compradas + bonificadas
    baseNeta *= elegida.cantidad / (elegida.cantidad + elegida.bonificacion);
  }
  const double costeConIva = baseNeta * (1.0 + ivaPct / 100.0);
  m_ultimoCosteCompraOnline = costeConIva;

  // Desglose completo en el tooltip para auditar cada descuento e impuesto
  QStringList lineasTip;
  lineasTip << tr("Fecha: %1 (%2)").arg(elegida.fecha, elegida.origen);
  lineasTip << tr("Costo bruto: %1 €").arg(elegida.costo, 0, 'f', 4);
  lineasTip << tr("Dto. línea: %1 %").arg(elegida.dtoLinea, 0, 'f', 2);
  lineasTip << tr("Dto. pedido: %1 %").arg(elegida.dtoPedido, 0, 'f', 2);
  if (elegida.bonificacion > 0.0) {
    lineasTip << tr("Bonificación: %1 uds sobre %2 uds")
                     .arg(elegida.bonificacion, 0, 'f', 0)
                     .arg(elegida.cantidad, 0, 'f', 0);
  }
  lineasTip << tr("Base neta: %1 €").arg(baseNeta, 0, 'f', 4);
  lineasTip << tr("IVA: %1 %").arg(ivaPct, 0, 'f', 2);
  lineasTip << tr("Coste final c/IVA: %1 €").arg(costeConIva, 0, 'f', 4);
  m_tooltipUltimoCosteOnline = lineasTip.join('\n');
}

/**
 * @brief Actualiza en dos filas limpias el último coste de compra c/IVA y el margen respecto al precio final online.
 */
void Articulos::refrescarEtiquetaUltimoCosteOnline(double precioFinalOnline) {
  if (m_ultimoCosteCompraOnline < 0.0) {
    const QString tipSinCompras =
        tr("No se encontraron compras registradas en local ni en la nube para este artículo.");
    ui->labelUltimoCosteOnline->setStyleSheet("color: #757575;");
    ui->labelUltimoCosteOnline->setText(tr("Sin compras"));
    ui->labelUltimoCosteOnline->setToolTip(tipSinCompras);
    ui->labelMargenOnline->setStyleSheet("color: #757575;");
    ui->labelMargenOnline->setText(QStringLiteral("—"));
    ui->labelMargenOnline->setToolTip(tipSinCompras);
    return;
  }

  const double diff = precioFinalOnline - m_ultimoCosteCompraOnline;
  const double margenPct = (precioFinalOnline > 0.0)
                               ? (diff / precioFinalOnline) * 100.0
                               : 0.0;
  const QString signo = (diff >= 0.0) ? QStringLiteral("+") : QString();

  // Código semáforo para el margen: rojo bajo coste, naranja < 15 %, verde normal
  QString color;
  if (diff < 0.0) {
    color = QStringLiteral("#c62828");
  } else if (margenPct < 15.0) {
    color = QStringLiteral("#e65100");
  } else {
    color = QStringLiteral("#1b5e20");
  }

  ui->labelUltimoCosteOnline->setStyleSheet("color: #263238;");
  ui->labelUltimoCosteOnline->setText(
      QString("%1 €").arg(m_ultimoCosteCompraOnline, 0, 'f', 2));
  ui->labelUltimoCosteOnline->setToolTip(m_tooltipUltimoCosteOnline);

  ui->labelMargenOnline->setStyleSheet(QString("color: %1;").arg(color));
  ui->labelMargenOnline->setText(
      QString("%1%2 € (%3%)")
          .arg(signo)
          .arg(diff, 0, 'f', 2)
          .arg(margenPct, 0, 'f', 1));
  ui->labelMargenOnline->setToolTip(m_tooltipUltimoCosteOnline);
}

bool Articulos::validarFechasOfertaOnline() {
  // Sin permiso tienda_online no validar ni cambiar a la pestaña oculta
  if (!conf || !conf->permisos() || !conf->permisos()->tiene("tienda_online"))
    return true;

  if (!ui->checkBoxProgramarOferta->isChecked())
    return true;

  if (ui->dateEditFinOferta->date() < ui->dateEditInicioOferta->date()) {
    QMessageBox::warning(
        this, tr("Fechas de oferta incorrectas"),
        tr("La fecha de fin de la oferta no puede ser anterior a la fecha de inicio."));
    ui->tabWidget->setCurrentWidget(ui->tabTiendaOnline);
    ui->dateEditFinOferta->setFocus();
    return false;
  }
  return true;
}

void Articulos::recargarTabla() {
  qDebug() << "Cargando artículos desde:" << conf->getConexionCommon();

  QString pvpQuery = conf->getUsarPreciosLocales()
                         ? "IF(pt.pvp IS NOT NULL, pt.pvp, a.pvp)"
                         : "a.pvp";

  // Mantener los índices 0..17 intactos para QDataWidgetMapper y añadir al final las columnas online
  QString sql =
      QString("SELECT a.cod, a.descripcion, %1 as pvp, a.iva, 0 as stock, "
              "a.min, a.max, "
              "0 as pendientes_pedido, 0 as encargados, a.ultima_venta, "
              "a.ultimo_pedido, "
              "a.familia, a.precio_compra, a.fabricante, a.foto, a.notas, "
              "a.formato, a.cantformato, "
              "a.disponible_online, a.descuento_online, a.precio_online, "
              "a.nombre_online, a.descripcion_online, a.peso_gramos, "
              "a.stock_minimo_online, a.fecha_inicio_oferta, a.fecha_fin_oferta, "
              "a.destacado_online, a.solo_recogida_tienda, a.envio_frio, "
              "a.permitir_sin_stock, a.wc_product_id, a.wc_media_id, "
              "a.wc_media_hash "
              "FROM articulos a "
              "LEFT JOIN precios_tienda pt ON a.cod = pt.cod_articulo")
          .arg(pvpQuery);

  modeloTabla->setQuery(sql, QSqlDatabase::database(conf->getConexionCommon()));
  if (mapper) mapper->setModel(modeloTabla);
}

void Articulos::cargarCompras() {
  if (!modeloCompras) return;
  modeloCompras->clear();
  QString codArticulo = ui->lineEditCod->text();
  QSqlDatabase db = QSqlDatabase::database(conf->getConexionLocal());

  if (ui->radioButtonFacturas->isChecked()) {
    QSqlQuery query(db);
    query.prepare(
        "SELECT `nDocumento` as 'Nº Factura', `pedidos`.`idProveedor` as 'Cód Prov', `cantidad` as 'Uds', "
        "`bonificacion` as 'Bonif', `costo` as 'Costo Bruto', `descuento1` as '% Dto', DATE_FORMAT(`pedidos`.`fechaPedido`, '%Y-%m-%d') as 'Fecha' "
        "FROM `lineaspedido` "
        "JOIN `pedidos` on `nDocumento` = `pedidos`.`npedido` "
        "WHERE `cod` = ? ORDER BY `pedidos`.`fechaPedido` DESC");
    query.addBindValue(codArticulo);
    query.exec();
    modeloCompras->setQuery(query);
    if (modeloCompras->lastError().isValid())
      qDebug() << modeloCompras->lastError();
    ui->tableViewCompras->setModel(modeloCompras);
    ui->tableViewCompras->resizeColumnsToContents();
  }
  if (ui->radioButtonMeses->isChecked()) {
    QSqlQuery query(db);
    query.prepare(
        "SELECT YEAR(pedidos.fechaPedido) as 'Año', MONTH(pedidos.fechaPedido) as 'Mes', "
        "sum(cantidad) as 'Uds', sum(bonificacion) as 'Bonif' "
        "FROM lineaspedido JOIN pedidos ON nDocumento = pedidos.npedido "
        "WHERE cod = ? "
        "GROUP BY YEAR(pedidos.fechaPedido) DESC , MONTH(pedidos.fechaPedido) "
        "DESC");
    query.addBindValue(codArticulo);
    query.exec();
    modeloCompras->setQuery(query);
    if (modeloCompras->lastError().isValid())
      qDebug() << modeloCompras->lastError();
    ui->tableViewCompras->setModel(modeloCompras);
    ui->tableViewCompras->resizeColumnsToContents();
  }
  if (ui->radioButtonAnos->isChecked()) {
    QSqlQuery query(db);
    query.prepare(
        "SELECT YEAR(pedidos.fechaPedido) as 'Año', sum(cantidad) as 'Uds', sum(bonificacion) as 'Bonif' "
        "FROM lineaspedido JOIN pedidos ON nDocumento = pedidos.npedido "
        "WHERE cod = ? "
        "GROUP BY YEAR(pedidos.fechaPedido) DESC");
    query.addBindValue(codArticulo);
    query.exec();
    modeloCompras->setQuery(query);
    ui->tableViewCompras->setModel(modeloCompras);
    ui->tableViewCompras->resizeColumnsToContents();
  }
  if (ui->radioButtonProveedores->isChecked()) {
    QSqlQuery query(db);
    query.prepare(
        "SELECT proveedores.idProveedor as 'Cód Prov', proveedores.nombre as 'Proveedor', "
        "SUM(lp.cantidad) as 'Uds', SUM(lp.bonificacion) as 'Bonif', "
        "ROUND(SUM("
        "  lp.costo * (1 - COALESCE(lp.descuento1, 0)/100) * "
        "  (1 - COALESCE(p.descuento, 0)/100) * "
        "  (1 + i.porcentaje/100 + i.recargo/100) * "
        "  lp.cantidad"
        ") / SUM(lp.cantidad + lp.bonificacion), 2) as 'Costo Medio con IVA y "
        "RE' "
        "FROM lineaspedido lp "
        "JOIN pedidos p ON lp.nDocumento = p.npedido "
        "JOIN proveedores ON p.idProveedor = proveedores.idProveedor "
        "LEFT JOIN impuestos i ON i.porcentaje = lp.tipoIva "
        "WHERE lp.cod = ? "
        "AND YEAR(p.fechaPedido) >= YEAR(CURDATE()) - 1 "
        "GROUP BY proveedores.idProveedor, proveedores.nombre");
    query.addBindValue(codArticulo);
    query.exec();
    modeloCompras->setQuery(query);
    ui->tableViewCompras->setModel(modeloCompras);
    ui->tableViewCompras->hideColumn(0); // Ocultar ID del proveedor
    ui->tableViewCompras->resizeColumnsToContents();
  }
}

void Articulos::cargarCodAux() {
  QString codSanitizado = escSQL(ui->lineEditCod->text().trimmed());
  if (modeloAux) {
    delete modeloAux;
    modeloAux = nullptr;
  }
  modeloAux = new QSqlTableModel(
      this, QSqlDatabase::database(conf->getConexionLocal()));
  modeloAux->setTable("codaux");
  // Evitar escrituras implícitas por fila; las altas y bajas se gestionan por SQL explícito
  modeloAux->setEditStrategy(QSqlTableModel::OnManualSubmit);

  // Se sanitiza la entrada rodeándola con comillas simples y escapando comillas
  // y barras internas (evita inyección vía backslash)
  modeloAux->setFilter(QString("cod = '%1'").arg(codSanitizado));

  modeloAux->select();

  // Cabeceras legibles y ocultación de columnas técnicas de sincronización
  const int colId = modeloAux->fieldIndex("id");
  const int colCod = modeloAux->fieldIndex("cod");
  const int colAux = modeloAux->fieldIndex("aux");
  const int colTienda = modeloAux->fieldIndex("id_tienda_origen");
  const int colUpdated = modeloAux->fieldIndex("updated_at");

  if (colCod >= 0) {
    modeloAux->setHeaderData(colCod, Qt::Horizontal, tr("Código"));
  }
  if (colAux >= 0) {
    modeloAux->setHeaderData(colAux, Qt::Horizontal, tr("Código auxiliar"));
  }

  ui->tableViewAux->setModel(modeloAux);
  ui->tableViewAux->setEditTriggers(QAbstractItemView::NoEditTriggers);
  ui->tableViewAux->setSelectionBehavior(QAbstractItemView::SelectRows);
  ui->tableViewAux->setSelectionMode(QAbstractItemView::SingleSelection);

  if (colId >= 0) ui->tableViewAux->hideColumn(colId);
  if (colTienda >= 0) ui->tableViewAux->hideColumn(colTienda);
  if (colUpdated >= 0) ui->tableViewAux->hideColumn(colUpdated);

  ui->tableViewAux->resizeColumnsToContents();
  ui->tableViewAux->horizontalHeader()->setStretchLastSection(true);
}

void Articulos::llenarComboFormatos() {
  QSqlQuery consulta =
      base.devolverTablaCompleta(conf->getConexionLocal(), "formatos");
  consulta.first();
  do {
    ui->comboBoxFormato->addItem(consulta.value("formato").toString());
  } while (consulta.next());
}

void Articulos::llenarStockRemoto(QString ean) {
  const QString eanLimpio = ean.trimmed();
  if (eanLimpio.isEmpty()) {
    return;
  }

  // Obtener identificador y nombre de la tienda local para evitar duplicarla
  // y poder resolver idTienda al abrir comprasVentasRemoto.
  const QString connLocal = conf ? conf->getConexionLocal() : QString("DB");
  int idTiendaLocal = conf ? conf->getIdTienda() : 0;
  QString nombreTiendaLocal = base.nombreConexionLocal().trimmed();
  QMap<QString, int> idPorNombreTienda;

  if (QSqlDatabase::contains(connLocal) &&
      QSqlDatabase::database(connLocal, false).isOpen()) {
    QSqlQuery qTiendasLocal(QSqlDatabase::database(connLocal, false));
    if (qTiendasLocal.exec("SELECT id, nombre, local FROM tiendas")) {
      while (qTiendasLocal.next()) {
        const int idT = qTiendasLocal.value("id").toInt();
        const QString nomT = qTiendasLocal.value("nombre").toString().trimmed();
        const bool esLocal = (qTiendasLocal.value("local").toInt() == 1);
        if (!nomT.isEmpty()) {
          idPorNombreTienda.insert(nomT.toLower(), idT);
        }
        if (esLocal) {
          if (idTiendaLocal <= 0) {
            idTiendaLocal = idT;
          }
          if (nombreTiendaLocal.isEmpty()) {
            nombreTiendaLocal = nomT;
          }
        }
      }
    }
  }

  // Refrescar la lista de conexiones directas activas en este momento
  if (conf) {
    listaConexionesRemotas = conf->getNombreConexionesActivas();
  }

  // Registro de tiendas ya mostradas (nombre en minúsculas) para no duplicarlas
  // entre la fase directa y el fallback de la Nube.
  QSet<QString> tiendasAgregadas;

  // ── FASE 1: Tiendas con conexión directa online ───────────────────────────
  for (int i = 0; i < listaConexionesRemotas.length(); i++) {
    const QString conn = listaConexionesRemotas.at(i).trimmed();
    const QString claveNombre = conn.toLower();

    if (conn.isEmpty() ||
        conn.compare(connLocal, Qt::CaseInsensitive) == 0 ||
        (!nombreTiendaLocal.isEmpty() &&
         conn.compare(nombreTiendaLocal, Qt::CaseInsensitive) == 0) ||
        tiendasAgregadas.contains(claveNombre)) {
      continue;
    }

    // open=false evita bloqueos intentando reconectar un equipo desconectado
    if (!QSqlDatabase::contains(conn) ||
        !QSqlDatabase::database(conn, false).isOpen()) {
      qDebug() << "Saltando conexión remota no abierta:" << conn;
      continue;
    }

    QString stockStr = base.sumarStockArticulo(eanLimpio, conn);
    if (stockStr == "Desconocido") {
      // Si la consulta falló en caliente, dejamos que la Fase 2 la resuelva vía Nube
      qDebug() << "Conexión remota caída al consultar stock, se intentará vía Nube:" << conn;
      continue;
    }
    if (stockStr.isEmpty()) {
      stockStr = "0";
    }

    QSqlDatabase dbRem = QSqlDatabase::database(conn, false);

    QTreeWidgetItem *item = new QTreeWidgetItem(ui->treeWidgetStockTiendas);
    item->setText(0, conn);
    item->setData(0, Qt::UserRole, idPorNombreTienda.value(claveNombre, 0));
    item->setData(0, Qt::UserRole + 1, conn);
    item->setText(1, stockStr);

    // Calcular pendientes remotos en las tablas temporales de la tienda remota
    // rE: Entradas de género temporales pendientes
    // rS: Salidas de género temporales pendientes
    // rP: Pedidos preparados temporales sin aceptar
    double rE = 0, rS = 0, rP = 0;
    QSqlQuery qRE(dbRem);
    qRE.prepare("SELECT sum(cantidad) FROM entradaGenero_tmp WHERE cod = ?");
    qRE.bindValue(0, eanLimpio);
    if (qRE.exec() && qRE.next())
      rE = qRE.value(0).toDouble();

    QSqlQuery qRS(dbRem);
    qRS.prepare("SELECT sum(cantidad) FROM salidaGenero_tmp WHERE cod = ?");
    qRS.bindValue(0, eanLimpio);
    if (qRS.exec() && qRS.next())
      rS = qRS.value(0).toDouble();

    QSqlQuery qRP(dbRem);
    qRP.prepare("SELECT sum(cantidad + bonificacion) FROM lineaspedido_tmp "
                "WHERE cod = ?");
    qRP.bindValue(0, eanLimpio);
    if (qRP.exec() && qRP.next())
      rP = qRP.value(0).toDouble();

    QStringList pList;
    if (rE > 0)
      pList << QString("E:%1").arg(rE);
    if (rS > 0)
      pList << QString("S:%1").arg(rS);
    if (rP > 0)
      pList << QString("P:%1").arg(rP);
    item->setText(2, pList.join("|"));

    // Desglose de lotes de la tienda remota
    QSqlQuery lotes = base.lotesProducto(eanLimpio, conn);
    while (lotes.next()) {
      double cVal = lotes.record().value("cantidad").toDouble();
      if (cVal == 0) continue; // Evitar mostrar registros huérfanos con cantidad 0
      QTreeWidgetItem *lote = new QTreeWidgetItem(item);
      const QVariant fVar = lotes.record().value("fecha");
      const QString fStr = fVar.toDate().isValid()
                               ? fVar.toDate().toString("yyyy-MM-dd")
                               : fVar.toString();
      lote->setText(0, fStr);
      lote->setText(1, lotes.record().value("cantidad").toString());
      QString L = lotes.value("lote").toString();
      if (!L.isEmpty())
        lote->setText(0, lote->text(0) + " (Lote: " + L + ")");
    }

    tiendasAgregadas.insert(claveNombre);
  }

  // ── FASE 2: Tiendas offline obtenidas desde la Nube ───────────────────────
  const bool nubeDisponible =
      QSqlDatabase::contains(SyncManager::CONEXION_NUBE) &&
      QSqlDatabase::database(SyncManager::CONEXION_NUBE, false).isOpen();
  if (!nubeDisponible) {
    return;
  }

  QSqlDatabase dbNube = QSqlDatabase::database(SyncManager::CONEXION_NUBE, false);
  QSqlQuery qTiendasNube(dbNube);
  qTiendasNube.prepare("SELECT id, nombre FROM tiendas WHERE id != ? ORDER BY nombre ASC");
  qTiendasNube.bindValue(0, idTiendaLocal);
  if (!qTiendasNube.exec()) {
    qWarning() << "Articulos::llenarStockRemoto error listando tiendas en Nube:"
               << qTiendasNube.lastError().text();
    return;
  }

  // Marcado visual suave acorde al tema claro global para distinguir datos de la Nube
  const QBrush fondoNube(QColor("#e3f2fd"));
  const QBrush textoNube(QColor("#1565c0"));
  const QString tooltipNube =
      tr("Datos obtenidos desde la Nube (ordenador remoto desconectado). "
         "Los pendientes temporales (E/S/P) requieren conexión directa.");

  while (qTiendasNube.next()) {
    const int idTienda = qTiendasNube.value("id").toInt();
    const QString nombreTienda = qTiendasNube.value("nombre").toString().trimmed();
    const QString claveNombre = nombreTienda.toLower();

    if (claveNombre.isEmpty() || tiendasAgregadas.contains(claveNombre) ||
        (!nombreTiendaLocal.isEmpty() &&
         claveNombre == nombreTiendaLocal.toLower())) {
      continue;
    }

    // Consultar stock agregado de la tienda en stock_tiendas_nube
    double stockNube = 0.0;
    QSqlQuery qStockNube(dbNube);
    qStockNube.prepare("SELECT COALESCE(SUM(cantidad), 0) FROM stock_tiendas_nube "
                       "WHERE id_tienda = ? AND cod = ?");
    qStockNube.bindValue(0, idTienda);
    qStockNube.bindValue(1, eanLimpio);
    if (qStockNube.exec() && qStockNube.next()) {
      stockNube = qStockNube.value(0).toDouble();
    }

    QTreeWidgetItem *item = new QTreeWidgetItem(ui->treeWidgetStockTiendas);
    item->setText(0, nombreTienda + " (Nube)");
    item->setData(0, Qt::UserRole, idTienda);
    item->setData(0, Qt::UserRole + 1, nombreTienda);
    item->setText(1, QString::number(stockNube));
    item->setText(2, "Nube");
    for (int col = 0; col < 3; ++col) {
      item->setBackground(col, fondoNube);
      item->setForeground(col, textoNube);
      item->setToolTip(col, tooltipNube);
    }

    // Consultar desglose de lotes en stock_tiendas_nube (formato "yyyy-MM-dd")
    QSqlQuery qLotesNube(dbNube);
    qLotesNube.prepare("SELECT COALESCE(lote, '') AS lote, "
                       "DATE_FORMAT(fecha, '%Y-%m-%d') AS fecha, "
                       "SUM(cantidad) AS cantidad "
                       "FROM stock_tiendas_nube "
                       "WHERE id_tienda = ? AND cod = ? AND cantidad != 0 "
                       "GROUP BY COALESCE(lote, ''), fecha "
                       "HAVING SUM(cantidad) != 0 "
                       "ORDER BY fecha ASC");
    qLotesNube.bindValue(0, idTienda);
    qLotesNube.bindValue(1, eanLimpio);
    if (qLotesNube.exec()) {
      while (qLotesNube.next()) {
        const double cVal = qLotesNube.value("cantidad").toDouble();
        if (cVal == 0) {
          continue;
        }
        QTreeWidgetItem *loteItem = new QTreeWidgetItem(item);
        QString textoFecha = qLotesNube.value("fecha").toString();
        const QString loteStr = qLotesNube.value("lote").toString().trimmed();
        if (!loteStr.isEmpty()) {
          textoFecha += " (Lote: " + loteStr + ")";
        }
        loteItem->setText(0, textoFecha);
        loteItem->setText(1, QString::number(cVal));
        for (int col = 0; col < 3; ++col) {
          loteItem->setBackground(col, fondoNube);
          loteItem->setForeground(col, textoNube);
          loteItem->setToolTip(col, tooltipNube);
        }
      }
    }

    tiendasAgregadas.insert(claveNombre);
  }
}

DatosGrafico Articulos::extraerVentasPorFechas(QSqlQueryModel *modelo) {
  DatosGrafico datos;

  if (!modelo || modelo->rowCount() == 0 || modelo->columnCount() < 3)
    return datos; // modelo vacío o mal estructurado

  while (modelo->canFetchMore()) {
    modelo->fetchMore();
  }

  QString nombreProducto = modelo->data(modelo->index(0, 0)).toString();
  datos.titulo = QString("Evolución de ventas: %1").arg(nombreProducto);
  QString formatoFecha;
  QString granularidad;
  QString muestra = modelo->data(modelo->index(0, 1)).toString();
  if (muestra.contains("-")) {
    if (muestra.size() == 7) {
      formatoFecha = "yyyy-MM";
      granularidad = "mes";
    } else if (muestra.size() == 10) {
      formatoFecha = "yyyy-MM-dd";
      granularidad = "dia";
    }
  } else {
    formatoFecha = "yyyy";
    granularidad = "ano";
  }

  QDate fechaMin = QDate::fromString(
      modelo->data(modelo->index(modelo->rowCount() - 1, 1)).toString(),
      formatoFecha);
  QDate fechaMax = QDate::fromString(
      modelo->data(modelo->index(0, 1)).toString(), formatoFecha);
  QList<double> serieUnica;

  QMap<QString, double> mapaDatos;
  for (int fila = 0; fila < modelo->rowCount(); ++fila) {
    QString fecha = modelo->data(modelo->index(fila, 1)).toString();
    double cantidad = modelo->data(modelo->index(fila, 2)).toDouble();
    mapaDatos[fecha] += cantidad;
  }

  if (granularidad.isEmpty() || !fechaMin.isValid() || !fechaMax.isValid() ||
      fechaMin > fechaMax) {
    return datos;
  }

  QDate actual = fechaMin;

  while (actual <= fechaMax) {
    QString clave = actual.toString(formatoFecha);
    double cantidad = mapaDatos.value(clave, 0);

    datos.categorias << clave;
    serieUnica << cantidad;

    if (granularidad == "dia")
      actual = actual.addDays(1);
    else if (granularidad == "mes")
      actual = actual.addMonths(1);
    else if (granularidad == "ano")
      actual = actual.addYears(1);
  }

  datos.series << serieUnica;
  datos.nombresSeries << "Ventas uds.";

  return datos;
}

QStringList Articulos::crearConexionesRemotas(QSqlQuery consultaRemota) {
  Q_UNUSED(consultaRemota);
  return QStringList();
}

void Articulos::cargarDatosGrafico(DatosGrafico nuevosDatos) {
  if (!graficoVentas) {
    qDebug() << "Grafico es nullptr";
    return;
  }
  QString tit = nuevosDatos.titulo;
  QStringList cat = nuevosDatos.categorias;
  QList<QList<double>> ser = nuevosDatos.series;
  QStringList nomSer = nuevosDatos.nombresSeries;
  QList<QColor> color = {Qt::darkGreen};
  graficoVentas->configurar(tit, cat, ser, nomSer, color);
}

void Articulos::cargarVentas() {
  if (!modeloVentas) return;
  modeloVentas->clear();
  QString codArticulo = ui->lineEditCod->text();
  QSqlDatabase db = QSqlDatabase::database(conf->getConexionLocal());

  if (ui->radioButtonVentasMes->isChecked()) {
    QSqlQuery query(db);
    query.prepare(
        "SELECT descripcion , DATE_FORMAT(fecha, '%Y-%m') , sum(cantidad) "
        "from lineasticket WHERE cod = ? "
        "GROUP BY YEAR(fecha) desc , MONTH(fecha) desc");
    query.addBindValue(codArticulo);
    query.exec();
    modeloVentas->setQuery(query);
    if (modeloVentas->lastError().isValid())
      qDebug() << modeloVentas->lastError();
    modeloVentas->setHeaderData(0, Qt::Horizontal, "Artículo");
    modeloVentas->setHeaderData(1, Qt::Horizontal, "Fecha");
    modeloVentas->setHeaderData(2, Qt::Horizontal, "Cantidad");

    ui->tableViewVentas->setModel(modeloVentas);
    ui->tableViewVentas->resizeColumnsToContents();
    DatosGrafico nuevosDatos = extraerVentasPorFechas(modeloVentas);
    cargarDatosGrafico(nuevosDatos);
  }
  if (ui->radioButtonVentasDia->isChecked()) {
    QSqlQuery query(db);
    query.prepare("SELECT descripcion , DATE_FORMAT(fecha, '%Y-%m-%d') , "
                  "sum(cantidad), precio FROM "
                  "lineasticket WHERE cod = ? group by fecha desc");
    query.addBindValue(codArticulo);
    query.exec();
    modeloVentas->setQuery(query);
    if (modeloVentas->lastError().isValid())
      qDebug() << modeloVentas->lastError();
    modeloVentas->setHeaderData(0, Qt::Horizontal, "Producto");
    modeloVentas->setHeaderData(1, Qt::Horizontal, "Fecha");
    modeloVentas->setHeaderData(2, Qt::Horizontal, "Cantidad");
    modeloVentas->setHeaderData(3, Qt::Horizontal, "Precio");
    ui->tableViewVentas->setModel(modeloVentas);
    ui->tableViewVentas->resizeColumnsToContents();
    DatosGrafico nuevosDatos = extraerVentasPorFechas(modeloVentas);
    cargarDatosGrafico(nuevosDatos);
  }
  if (ui->radioButtonVentasAno->isChecked()) {
    modeloVentas->clear();
    QSqlQuery query(db);
    query.prepare("SELECT descripcion , YEAR(fecha) , sum(cantidad) "
                  "from lineasticket WHERE cod = ? "
                  "GROUP BY YEAR(fecha) desc");
    query.addBindValue(codArticulo);
    query.exec();
    modeloVentas->setQuery(query);

    if (modeloVentas->lastError().isValid())
      qDebug() << modeloVentas->lastError();
    modeloVentas->setHeaderData(0, Qt::Horizontal, "Artículo");
    modeloVentas->setHeaderData(1, Qt::Horizontal, "Año");
    modeloVentas->setHeaderData(2, Qt::Horizontal, "Cantidad");

    ui->tableViewVentas->setModel(modeloVentas);
    ui->tableViewVentas->resizeColumnsToContents();
    DatosGrafico nuevosDatos = extraerVentasPorFechas(modeloVentas);
    cargarDatosGrafico(nuevosDatos);
  }
}

bool Articulos::eventFilter(QObject *obj, QEvent *event) {
  if (obj == ui->lineEditCod) {
    if (event->type() == QEvent::MouseButtonPress) {
      borrarFormulario();
      return true;
    }
  }
  return false;
}

void Articulos::keyPressEvent(QKeyEvent *e) {
  if (e->key() == Qt::Key_F11) {
    if (conf && conf->permisos()) {
      if (conf->permisos()->tiene("articulos.borrar"))
        ui->pushButtonBorrar->setEnabled(true);
      if (conf->permisos()->tiene("articulos.cambiar_codigo"))
        ui->pushButtonCambiarCodigo->setEnabled(true);
    }
  }
}

void Articulos::borrarFormulario() {
  foreach (QLineEdit *le, ui->General->findChildren<QLineEdit *>()) {
    le->clear();
  }
  ui->dateEditUltimaVenta->setDate(QDate(2000, 1, 1));
  ui->dateEditUltimoPedido->setDate(QDate(2000, 1, 1));
  ui->labelFoto->clear();
  ui->labelNombreProducto->clear();
  ui->labelPrecioGrande->setText("0.00 €");
  ui->comboBoxFormato->setCurrentIndex(0);
  ui->pushButtonCambiarCodigo->setEnabled(false);
  ui->textEditNotas->clear(); // Limpiar el editor de notas enriquecidas

  // Restablecer campos de la pestaña Tienda Online y último coste de compra
  m_ultimoCosteCompraOnline = -1.0;
  m_tooltipUltimoCosteOnline.clear();
  cargarDatosOnlineEnFormulario(DatosOnlineArticulo());
  refrescarEtiquetaUltimoCosteOnline(0.0);

  // Restablecer pestaña Promociones y Packs
  ui->tableWidgetPromocionesArt->setRowCount(0);
  {
    QSignalBlocker blocker(ui->checkBoxEsPack);
    ui->checkBoxEsPack->setChecked(false);
  }
  ui->widgetContenidoPack->setEnabled(false);
  ui->tableWidgetComponentesPack->setRowCount(0);
  ui->labelResumenPack->setText(tr("Sin componentes definidos."));

  // Restablecer pestaña Etiquetas
  if (ui->listWidgetEtiquetasArt) {
    ui->listWidgetEtiquetasArt->clear();
  }
  cargarEtiquetasCatalogoCombo();
}

void Articulos::on_pushButtonAnterior_clicked() {
  borrarFormulario();
  if (mapper) {
    mapper->toPrevious();
    refrescarBotones(mapper->currentIndex());
  }
}

void Articulos::on_pushButtonSiguiente_clicked() {
  borrarFormulario();
  if (mapper) {
    mapper->toNext();
    refrescarBotones(mapper->currentIndex());
  }
}

void Articulos::on_pushButtonModificar_clicked() {
  // Comprobar que el código del artículo no esté vacío antes de guardar o modificar
  if (ui->lineEditCod->text().trimmed().isEmpty()) {
    QMessageBox::warning(this, tr("ATENCIÓN"),
                         tr("No se pueden guardar los cambios de un artículo sin código. Por favor, introduzca un código válido."));
    ui->lineEditCod->setFocus();
    return;
  }

  // Validar fechas de oferta online si están activadas
  if (!validarFechasOfertaOnline()) {
    return;
  }

  QStringList datos = recogerDatosFormulario();
  DatosOnlineArticulo datosOnline = recogerDatosOnlineFormulario();
  QString cod = ui->lineEditCod->text().trimmed();
  int idx = mapper ? mapper->currentIndex() : 0;

  QMessageBox msgBox(this);
  msgBox.setWindowTitle("Confirmar Cambios");
  msgBox.setText("¿Desea guardar los cambios realizados?");

  msgBox.setIcon(QMessageBox::Question);
  msgBox.setStandardButtons(QMessageBox::Save | QMessageBox::Cancel);
  msgBox.setDefaultButton(QMessageBox::Save);
  msgBox.setButtonText(QMessageBox::Save, "Guardar");
  msgBox.setButtonText(QMessageBox::Cancel, "Cancelar");

  if (msgBox.exec() == QMessageBox::Save) {
    QSqlDatabase dbLoc = QSqlDatabase::database(conf->getConexionLocal());

    // Capturar instantánea web previa para omitir llamadas HTTP si no hay cambios reales
    bool habiaAntes = false;
    DatosOnlineArticulo onlineAntes;
    QJsonObject payloadWebAntes;
    {
      QSqlQuery qAntes(dbLoc);
      qAntes.prepare(
          "SELECT a.*, pt.pvp AS pvp_local, f.wc_category_id AS fam_wc_cat_id, "
          "fab.nombre AS fab_nombre "
          "FROM articulos a "
          "LEFT JOIN precios_tienda pt ON a.cod = pt.cod_articulo "
          "LEFT JOIN familias f ON a.familia = f.id "
          "LEFT JOIN fabricantes fab ON a.fabricante = fab.id "
          "WHERE a.cod = ? LIMIT 1");
      qAntes.addBindValue(cod);
      if (qAntes.exec() && qAntes.first()) {
        habiaAntes = true;
        const QSqlRecord recAntes = qAntes.record();
        onlineAntes = baseDatos::extraerDatosOnline(recAntes);
        const double pvpAntes =
            (conf->getUsarPreciosLocales() && !recAntes.value("pvp_local").isNull())
                ? recAntes.value("pvp_local").toDouble()
                : recAntes.value("pvp").toDouble();
        const ModoActualizacionWoo modoAntes =
            (onlineAntes.wcProductId > 0) ? ModoActualizacionWoo::Rutinario
                                          : ModoActualizacionWoo::Completo;
        payloadWebAntes = WooCommerceClient::construirPayloadProducto(
            cod, recAntes.value("descripcion").toString().trimmed(),
            recAntes.value("notas").toString(), pvpAntes,
            recAntes.value("iva").toInt(), 0, recAntes.value("familia").toInt(),
            recAntes.value("fam_wc_cat_id").toInt(),
            recAntes.value("fab_nombre").toString().trimmed(), onlineAntes,
            onlineAntes.disponibleOnline, QString(), AccionImagenWoo::NoTocar,
            0, true, recAntes.value("formato").toString().trimmed(),
            recAntes.value("cantformato").toDouble(), 0, modoAntes);
      }
    }

    QString pvpLocalTxt = ui->lineEditPvp->text().trimmed();
    pvpLocalTxt.replace(',', '.');
    const double pvpEfectivoDespues =
        conf->getUsarPreciosLocales() ? pvpLocalTxt.toDouble()
                                      : datos.at(2).toDouble();

    bool ok = false;
    if (conf->getUsarPreciosLocales()) {
      // 1. Guardar PVP localmente (No sincronizado)
      QSqlQuery qLocal(dbLoc);
      qLocal.prepare(
          "INSERT INTO precios_tienda (cod_articulo, pvp, precio_venta) "
          "VALUES (?,?,?) ON DUPLICATE KEY UPDATE pvp=?, precio_venta=?");
      qLocal.bindValue(0, cod);
      qLocal.bindValue(1, pvpLocalTxt.toDouble());
      qLocal.bindValue(2, pvpLocalTxt.toDouble());
      qLocal.bindValue(3, pvpLocalTxt.toDouble());
      qLocal.bindValue(4, pvpLocalTxt.toDouble());
      qLocal.exec();

      // 2. Guardar el resto de campos globalmente (Sincronizado)
      // Para no alterar el PVP global de otras tiendas, mantenemos el PVP
      // original de 'articulos'
      QSqlQuery queryOri(dbLoc);
      queryOri.prepare("SELECT pvp FROM articulos WHERE cod = ?");
      queryOri.bindValue(0, cod);
      if (queryOri.exec() && queryOri.next()) {
        datos.replace(2, queryOri.value(0).toString());
      }
      ok = base.modificarArticulo(dbLoc, datos, cod, &datosOnline);
    } else {
      // Guardar todo de forma global
      ok = base.modificarArticulo(dbLoc, datos, cod, &datosOnline);

      // Limpiar excepción local si existiera
      QSqlQuery qDel(dbLoc);
      qDel.prepare("DELETE FROM precios_tienda WHERE cod_articulo = ?");
      qDel.bindValue(0, cod);
      qDel.exec();
    }

    if (ok) {
      QMessageBox::information(this, "Éxito",
                               "Cambios guardados correctamente.");
    } else {
      QMessageBox::critical(this, "Error",
                            "No se pudieron guardar los cambios.");
    }
    recargarTabla();
    if (mapper) {
      mapper->setCurrentIndex(idx);
      refrescarBotones(mapper->currentIndex());
    }
    // Tras guardar y refrescar la ficha: subir a la nube y solo llamar a WooCommerce si hubo cambios web reales
    if (ok) {
      if (auto *sm = SyncManager::instance()) {
        sm->sincronizar();
      }

      int famDespues = datos.at(11).toInt();
      int wcCatDespues = 0;
      if (famDespues > 0) {
        QSqlQuery qFam(dbLoc);
        qFam.prepare("SELECT wc_category_id FROM familias WHERE id = ? LIMIT 1");
        qFam.addBindValue(famDespues);
        if (qFam.exec() && qFam.first()) {
          wcCatDespues = qFam.value(0).toInt();
        }
      }

      const int fabIdDespues = datos.at(13).toInt();
      QString fabDespues;
      if (fabIdDespues > 0) {
        QSqlQuery qFab(dbLoc);
        qFab.prepare("SELECT nombre FROM fabricantes WHERE id = ? LIMIT 1");
        qFab.addBindValue(fabIdDespues);
        if (qFab.exec() && qFab.first()) {
          fabDespues = qFab.value(0).toString().trimmed();
        }
      }

      QString cantFormatoStr = datos.at(17).trimmed();
      cantFormatoStr.replace(',', '.');
      const bool esExistenteWeb = (onlineAntes.wcProductId > 0);
      const ModoActualizacionWoo modoDespues =
          esExistenteWeb ? ModoActualizacionWoo::Rutinario
                         : ModoActualizacionWoo::Completo;
      const QJsonObject payloadWebDespues =
          WooCommerceClient::construirPayloadProducto(
              cod, datos.at(1).trimmed(), datos.at(15), pvpEfectivoDespues,
              datos.at(3).toInt(), 0, famDespues, wcCatDespues, fabDespues,
              datosOnline, datosOnline.disponibleOnline, QString(),
              AccionImagenWoo::NoTocar, 0, true, datos.at(16).trimmed(),
              cantFormatoStr.toDouble(), 0, modoDespues);

      // Para productos ya existentes en la web, la sincronización automática rutinaria
      // no debe dispararse por cambios de imagen ni de descripción (evita pisar mejoras web).
      bool cambioFoto = false;
      if (!esExistenteWeb) {
        const QString fotoDespues = datos.at(14).trimmed();
        if (fotoDespues.isEmpty()) {
          cambioFoto = (onlineAntes.wcMediaId > 0);
        } else {
          const QString rutaDespues = base.resolverRutaImagen(fotoDespues);
          const QString hashDespues =
              (!rutaDespues.isEmpty() && QFile::exists(rutaDespues))
                  ? baseDatos::calcularSha256Archivo(rutaDespues)
                  : QString();
          cambioFoto = (!hashDespues.isEmpty() &&
                        (onlineAntes.wcMediaId <= 0 ||
                         hashDespues != onlineAntes.wcMediaHash));
        }
      }

      const bool cambioPayloadWeb =
          (!habiaAntes || payloadWebAntes != payloadWebDespues);
      const bool faltaEnlazarOnline =
          (datosOnline.disponibleOnline && onlineAntes.wcProductId <= 0);
      const bool huboCambiosWeb =
          cambioPayloadWeb || faltaEnlazarOnline || cambioFoto;

      if (huboCambiosWeb) {
        sincronizarArticuloConWooCommerce(cod, datosOnline, true, false);
      } else {
        qDebug() << "Omitida sincronización WooCommerce para" << cod
                 << ": sin modificaciones en campos web ni en la imagen.";
        if (onlineAntes.wcProductId > 0 && ui->labelEstadoWcArticulo) {
          ui->labelEstadoWcArticulo->setText(
              tr("Enlazado en WooCommerce (ID #%1 · Sin cambios web)")
                  .arg(onlineAntes.wcProductId));
        }
      }
    }
  }
}

void Articulos::on_pushButtonBorrar_clicked() {
  int i = mapper ? mapper->currentIndex() : 0;

  QMessageBox msgBox(this);
  msgBox.setWindowTitle("Confirmar Eliminación");
  msgBox.setText("¿Está seguro de que desea eliminar este artículo?");
  msgBox.setInformativeText("Esta acción borrará también los lotes asociados y "
                            "no se puede deshacer.");
  msgBox.setIcon(QMessageBox::Warning);
  msgBox.setStandardButtons(QMessageBox::Yes | QMessageBox::No);
  msgBox.setDefaultButton(QMessageBox::No);
  msgBox.setButtonText(QMessageBox::Yes, "Eliminar");
  msgBox.setButtonText(QMessageBox::No, "Cancelar");

  if (msgBox.exec() == QMessageBox::Yes) {
    QSqlDatabase db = QSqlDatabase::database(conf->getConexionLocal());
    if (!db.transaction()) {
      QMessageBox::critical(this, "Error",
                            "No se pudo iniciar la transacción de borrado.");
      return;
    }
    const QString codBorrar = ui->lineEditCod->text();
    const bool lotesOk = base.borrarLotesArticulo(conf->getConexionLocal(), codBorrar);
    const bool artOk = lotesOk && base.borrarArticulo(db, codBorrar);
    if (artOk && db.commit()) {
      QMessageBox::information(this, "Éxito",
                               "El artículo ha sido eliminado correctamente.");
    } else {
      db.rollback();
      QMessageBox::critical(this, "Error", "No se pudo eliminar el artículo.");
    }
    recargarTabla();
    if (mapper) {
      mapper->setCurrentIndex(qMax(0, i - 1));
      refrescarBotones(mapper->currentIndex());
    }
  }
}

namespace {
/**
 * @brief Obtiene la ruta de imagen actualmente guardada para un artículo en BD.
 */
QString obtenerFotoActualArticulo(const QString &conexionLocal,
                                  const QString &codArticulo) {
  const QString cod = codArticulo.trimmed();
  if (cod.isEmpty())
    return QString();
  QSqlDatabase db = QSqlDatabase::database(conexionLocal);
  if (!db.isValid() || !db.isOpen())
    return QString();
  QSqlQuery q(db);
  q.prepare("SELECT foto FROM articulos WHERE cod = ? LIMIT 1");
  q.bindValue(0, cod);
  if (q.exec() && q.next())
    return q.value(0).toString().trimmed();
  return QString();
}

/**
 * @brief Elimina del disco una imagen anterior si quedó sin referencias en BD
 * y pertenece al directorio de imágenes del programa.
 */
void limpiarFotoObsoletaEnDisco(const QString &dirImagenes,
                                const QString &fotoAnterior,
                                const QString &fotoNueva,
                                const QString &conexionLocal) {
  QString ant = fotoAnterior.trimmed();
  if (ant.isEmpty() || ant == fotoNueva.trimmed())
    return;

  if (QFileInfo(ant).fileName().compare("1.jpg", Qt::CaseInsensitive) == 0)
    return;

  QDir dirObj(dirImagenes);
  if (ant.startsWith("imagenes/") &&
      dirObj.dirName().compare("imagenes", Qt::CaseInsensitive) == 0 &&
      !dirObj.exists(ant)) {
    ant = ant.mid(9);
  }

  QSqlDatabase db = QSqlDatabase::database(conexionLocal);
  if (db.isValid() && db.isOpen()) {
    QSqlQuery qRef(db);
    qRef.prepare("SELECT COUNT(*) FROM articulos WHERE foto = ? OR foto = ?");
    qRef.bindValue(0, fotoAnterior.trimmed());
    qRef.bindValue(1, ant);
    if (qRef.exec() && qRef.next() && qRef.value(0).toInt() > 0)
      return;
  }

  const QString dirCanon = QFileInfo(dirImagenes).canonicalFilePath();
  const QFileInfo antInfo(dirObj.absoluteFilePath(ant));
  const QString antCanon = antInfo.canonicalFilePath();
  if (dirCanon.isEmpty() || antCanon.isEmpty() || !antInfo.exists())
    return;

  if (!antCanon.startsWith(dirCanon + "/") &&
      !antCanon.startsWith(dirCanon + QDir::separator())) {
    return;
  }

  if (!fotoNueva.trimmed().isEmpty()) {
    const QFileInfo nuevaInfo(dirObj.absoluteFilePath(fotoNueva.trimmed()));
    if (nuevaInfo.canonicalFilePath() == antCanon)
      return;
  }

  QFile::remove(antCanon);
}
} // namespace

void Articulos::on_pushButtonPonerFoto_clicked() {
  int curr = mapper ? mapper->currentIndex() : 0;
  QString dir = base.devolverDirectorio("imagenes");
  QString absoluteDir = QDir(dir).absolutePath();
  QString fichero =
      QFileDialog::getOpenFileName(this, "Elige el archivo", absoluteDir);

  if (fichero.isEmpty())
    return;

  const QString cod = ui->lineEditCod->text().trimmed();
  const QString fotoAnterior =
      obtenerFotoActualArticulo(conf->getConexionLocal(), cod);

  // Convertir a ruta relativa respecto al directorio de imágenes para mayor
  // portabilidad
  QString relativeFichero = QDir(absoluteDir).relativeFilePath(fichero);

  qDebug() << "Guardando imagen con ruta relativa:" << relativeFichero;
  base.modificarFotoArticulo(relativeFichero, ui->lineEditCod->text());
  limpiarFotoObsoletaEnDisco(absoluteDir, fotoAnterior, relativeFichero,
                             conf->getConexionLocal());
  recargarTabla();

  if (mapper) {
    mapper->setCurrentIndex(curr);
    refrescarBotones(mapper->currentIndex());
  }
  if (!cod.isEmpty()) {
    if (auto *sm = SyncManager::instance()) {
      sm->sincronizar();
    }
    const DatosOnlineArticulo onlineAct = recogerDatosOnlineFormulario();
    const QString hashNuevo = baseDatos::calcularSha256Archivo(
        base.resolverRutaImagen(relativeFichero));
    // Solo llamar a WooCommerce si la imagen realmente cambió (SHA-256 distinto) o aún no está enlazada
    if (!hashNuevo.isEmpty() &&
        (onlineAct.wcProductId <= 0 || onlineAct.wcMediaId <= 0 ||
         hashNuevo != onlineAct.wcMediaHash)) {
      sincronizarArticuloConWooCommerce(cod, onlineAct, true);
    } else {
      qDebug() << "Omitida subida de foto WooCommerce para" << cod
               << ": el contenido de la imagen no ha cambiado.";
    }
  }
}

/**
 * @brief Slot para buscar fotos del producto en internet, previsualizarlas y guardarlas en el directorio configurado.
 */
void Articulos::on_pushButtonBuscarFotoInternet_clicked() {
  QString desc = ui->lineEditDesc->text().trimmed();
  if (desc.isEmpty()) {
    QMessageBox::warning(this, tr("Buscar foto en Internet"),
                         tr("Debes introducir la descripción del producto para buscar su foto."));
    ui->lineEditDesc->setFocus();
    return;
  }

  int curr = mapper ? mapper->currentIndex() : 0;
  QString fabricante = ui->labelFabricante->text().trimmed();
  QString cod = ui->lineEditCod->text();
  const QString fotoAnterior =
      obtenerFotoActualArticulo(conf->getConexionLocal(), cod);

  // Abrir diálogo modal de búsqueda de fotos
  DialogBuscarFotoInternet dlg(desc, fabricante, cod.trimmed(), this);
  if (dlg.exec() == QDialog::Accepted) {
    QString relativeFile = dlg.getNombreFicheroRelativo();
    if (!relativeFile.isEmpty()) {
      qDebug() << "Asignando foto descargada al artículo:" << relativeFile << "para código:" << cod;
      base.modificarFotoArticulo(relativeFile, cod);
      limpiarFotoObsoletaEnDisco(base.devolverDirectorio("imagenes"),
                                 fotoAnterior, relativeFile,
                                 conf->getConexionLocal());
      ui->lineEditFoto->setText(relativeFile);
      recargarTabla();
      if (mapper) {
        mapper->setCurrentIndex(curr);
        refrescarBotones(mapper->currentIndex());
      }
      if (!cod.trimmed().isEmpty()) {
        if (auto *sm = SyncManager::instance()) {
          sm->sincronizar();
        }
        const DatosOnlineArticulo onlineAct = recogerDatosOnlineFormulario();
        const QString hashNuevo = baseDatos::calcularSha256Archivo(
            base.resolverRutaImagen(relativeFile));
        if (!hashNuevo.isEmpty() &&
            (onlineAct.wcProductId <= 0 || onlineAct.wcMediaId <= 0 ||
             hashNuevo != onlineAct.wcMediaHash)) {
          sincronizarArticuloConWooCommerce(cod.trimmed(), onlineAct, true);
        } else {
          qDebug() << "Omitida subida de foto web para" << cod.trimmed()
                   << ": el contenido de la imagen no ha cambiado.";
        }
      }
    }
  }
}

void Articulos::on_pushButtonBorrarFoto_clicked() {
  int curr = mapper ? mapper->currentIndex() : 0;
  const QString cod = ui->lineEditCod->text().trimmed();
  const QString fotoAnterior =
      obtenerFotoActualArticulo(conf->getConexionLocal(), cod);
  base.modificarFotoArticulo("", ui->lineEditCod->text());
  limpiarFotoObsoletaEnDisco(base.devolverDirectorio("imagenes"), fotoAnterior,
                             "", conf->getConexionLocal());
  recargarTabla();
  if (mapper) {
    mapper->setCurrentIndex(curr);
    refrescarBotones(mapper->currentIndex());
  }
  if (!cod.isEmpty()) {
    if (auto *sm = SyncManager::instance()) {
      sm->sincronizar();
    }
    const DatosOnlineArticulo onlineAct = recogerDatosOnlineFormulario();
    if (!fotoAnterior.trimmed().isEmpty() || onlineAct.wcMediaId > 0) {
      sincronizarArticuloConWooCommerce(cod, onlineAct, true);
    } else {
      qDebug() << "Omitido borrado de foto WooCommerce para" << cod
               << ": ya no tenía foto local ni enlazada.";
    }
  }
}

void Articulos::on_pushButtonRefrescar_clicked() {
  if (mapper) mapper->revert();
}

void Articulos::on_lineEditCodFamila_textChanged(const QString &arg1) {
  ui->labelFamilia->setText(base.nombreFamilia(arg1));
}

void Articulos::on_lineEditCodFabricante_textChanged(const QString &arg1) {
  ui->labelFabricante->setText(base.nombreFabricante(arg1));
}

void Articulos::on_lineEditDesc_returnPressed() {
  QSqlQuery consulta =
      base.buscarProducto(QSqlDatabase::database(conf->getConexionLocal()),
                          "articulos", ui->lineEditDesc->text());
  consulta.first();
  qDebug() << consulta.lastError().text();
  BuscarProducto *buscar = new BuscarProducto(this, consulta);
  if (buscar->exec() == QDialog::Accepted) {
    for (int i = 0;; i++) {
      if (i >= modeloTabla->rowCount()) {
        if (!modeloTabla->canFetchMore()) break;
        modeloTabla->fetchMore();
        if (i >= modeloTabla->rowCount()) break;
      }
      if (modeloTabla->record(i).value("cod").toString() == buscar->resultado) {
        if (mapper) mapper->setCurrentIndex(i);
        refrescarBotones(i);
        break;
      }
    }
  }
  delete buscar;
}

// Slot para realizar una búsqueda inteligente en el campo notas del artículo
void Articulos::on_pushButtonBuscarNotas_clicked() {
  // Ejecutar la consulta inteligente en la base de datos con el texto ingresado en lineEditDesc
  QSqlQuery consulta =
      base.buscarPorNotas(QSqlDatabase::database(conf->getConexionLocal()),
                          ui->lineEditDesc->text());
  consulta.first();
  BuscarPorNotas *buscarNotas = new BuscarPorNotas(this, consulta);
  if (buscarNotas->exec() == QDialog::Accepted) {
    // Si el usuario selecciona un artículo, actualizar la posición del mapper al código retornado
    for (int i = 0;; i++) {
      if (i >= modeloTabla->rowCount()) {
        if (!modeloTabla->canFetchMore()) break;
        modeloTabla->fetchMore();
        if (i >= modeloTabla->rowCount()) break;
      }
      if (modeloTabla->record(i).value("cod").toString() == buscarNotas->resultado) {
        if (mapper) mapper->setCurrentIndex(i);
        refrescarBotones(i);
        break;
      }
    }
  }
  delete buscarNotas;
}

/**
 * @brief Slot para generar automáticamente la ficha y descripción del producto actual con IA y búsqueda web.
 */
void Articulos::on_pushButtonGenerarDescripcionIA_clicked() {
  QString descripcion = ui->lineEditDesc->text().trimmed();
  if (descripcion.isEmpty()) {
    QMessageBox::warning(this, tr("Generar descripción con IA"),
                         tr("Debes introducir al menos la descripción o nombre del producto antes de generar su ficha técnica."));
    ui->lineEditDesc->setFocus();
    return;
  }

  QString fabricante = ui->labelFabricante->text().trimmed();
  QString familia = ui->labelFamilia->text().trimmed();
  QString formato = ui->comboBoxFormato->currentText().trimmed();
  QString ean = ui->lineEditCod->text().trimmed();
  QString notasPrevias = ui->textEditNotas->toPlainText().trimmed();

  // Abrir el diálogo modal de generación con IA asegurando composición exacta y confirmada
  DialogGenerarDescripcionIA dlg(descripcion, fabricante, familia, formato, ean, notasPrevias, this);
  if (dlg.exec() == QDialog::Accepted) {
    QString resultadoHtml = dlg.getDescripcionGenerada();
    if (!resultadoHtml.isEmpty()) {
      ui->textEditNotas->setHtml(resultadoHtml);
    }
  }
}

void Articulos::on_pushButtonCatalogadorLote_clicked() {
  if (!conf || !conf->permisos() ||
      !conf->permisos()->tiene("articulos.catalogador_ia")) {
    QMessageBox::warning(this, tr("Permiso denegado"),
                         tr("No tiene permiso para utilizar el catalogador IA masivo."));
    return;
  }
  DialogEnriquecimientoMasivo dlg(this);
  dlg.exec();
}

void Articulos::on_pushButtonFotosLote_clicked() {
  if (!conf || !conf->permisos() ||
      !conf->permisos()->tiene("articulos.fotos_masivo")) {
    QMessageBox::warning(this, tr("Permiso denegado"),
                         tr("No tiene permiso para utilizar la asignación masiva de fotos."));
    return;
  }
  int curr = mapper ? mapper->currentIndex() : 0;
  DialogFotosMasivo dlg(this);
  dlg.exec();
  recargarTabla();
  if (curr >= 0 && modeloTabla && curr < modeloTabla->rowCount()) {
    if (mapper) {
      mapper->setCurrentIndex(curr);
      refrescarBotones(mapper->currentIndex());
    }
  }
}

void Articulos::on_lineEditCod_returnPressed() {
  const QString codEntrada = ui->lineEditCod->text().trimmed();
  if (codEntrada.isEmpty()) {
    return;
  }

  for (int i = 0;; i++) {
    if (i >= modeloTabla->rowCount()) {
      if (!modeloTabla->canFetchMore()) break;
      modeloTabla->fetchMore();
      if (i >= modeloTabla->rowCount()) break;
    }
    if (modeloTabla->record(i).value("cod").toString().trimmed() == codEntrada) {
      if (mapper) mapper->setCurrentIndex(i);
      refrescarBotones(i);
      return;
    }
  }
  qDebug() << "MAL";
  QString cod =
      base.codigoDesdeAux(conf->getConexionLocal(), codEntrada);
  QSqlRecord registroProd =
      cod.isEmpty() ? QSqlRecord()
                    : base.consulta_producto(conf->getConexionLocal(), cod);

  if (!registroProd.isEmpty()) {
    ui->lineEditCod->setText(registroProd.value("cod").toString());
    emit on_lineEditCod_returnPressed();
    return;
  }
  // --- Búsqueda automática: primero en la nube, luego en tiendas remotas ---
  qDebug()
      << "Artículo no encontrado localmente. Iniciando búsqueda automática...";

  QString codBuscado = ui->lineEditCod->text();

  // 1) Buscar prioritariamente en la Nube central (SyncManager) o conexión Master
  QString connMaster;
  if (QSqlDatabase::contains(SyncManager::CONEXION_NUBE) &&
      QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen()) {
    connMaster = SyncManager::CONEXION_NUBE;
  } else {
    connMaster = conf->getConexionMaster();
  }
  if (!connMaster.isEmpty() && QSqlDatabase::database(connMaster).isOpen()) {
    qDebug() << "Buscando en la nube:" << connMaster;
    QSqlRecord registroNube = base.consulta_producto(connMaster, codBuscado);
    if (!registroNube.isEmpty()) {
      qDebug() << "Artículo encontrado en la nube. Preguntando al usuario...";
      QStringList datos;
      for (int j = 0; j < registroNube.count(); j++) {
        datos.append(registroNube.value(j).toString());
      }
      QMessageBox msgNube(this);
      msgNube.setWindowTitle("Artículo encontrado en la nube");
      msgNube.setText("¿UTILIZAR ESTOS DATOS?");
      msgNube.setInformativeText(datos.join("\n"));
      msgNube.setStandardButtons(QMessageBox::Ok | QMessageBox::Cancel);
      msgNube.setButtonText(QMessageBox::Ok, "Importar");
      msgNube.setButtonText(QMessageBox::Cancel, "Cancelar");
      if (msgNube.exec() == QMessageBox::Ok) {
        DatosOnlineArticulo online = baseDatos::extraerDatosOnline(registroNube);
        base.insertarArticulo(QSqlDatabase::database(conf->getConexionLocal()),
                              datos, &online);
        recargarTabla();
        emit on_lineEditCod_returnPressed();
        return;
      }
      // El usuario canceló: procedemos normalmente sin importar
      return;
    }
  } else {
    qDebug() << "Conexión Master no disponible o no abierta:" << connMaster;
  }

  // 2) Buscar en las tiendas remotas conectadas
  qDebug() << "Buscando en tiendas remotas. Conexiones:"
           << listaConexionesRemotas.length();
  for (int i = 0; i < listaConexionesRemotas.length(); i++) {
    QString connRemota = listaConexionesRemotas.at(i);

    // Saltar la conexión Master si ya está en la lista remota (evitar doble
    // búsqueda)
    if (connRemota == connMaster)
      continue;

    if (!QSqlDatabase::database(connRemota).isOpen()) {
      qDebug() << "Saltando conexión remota no abierta:" << connRemota;
      continue;
    }

    QSqlRecord registroRemoto = base.consulta_producto(connRemota, codBuscado);
    if (!registroRemoto.isEmpty()) {
      qDebug() << "Artículo encontrado en tienda remota:" << connRemota;
      QStringList datos;
      for (int j = 0; j < registroRemoto.count(); j++) {
        datos.append(registroRemoto.value(j).toString());
        qDebug() << registroRemoto.value(j).toString();
      }
      QMessageBox msgRemota(this);
      msgRemota.setWindowTitle(
          QString("Artículo encontrado en: %1").arg(connRemota));
      msgRemota.setText("¿UTILIZAR ESTOS DATOS?");
      msgRemota.setInformativeText(datos.join("\n"));
      msgRemota.setStandardButtons(QMessageBox::Ok | QMessageBox::Cancel);
      msgRemota.setButtonText(QMessageBox::Ok, "Importar");
      msgRemota.setButtonText(QMessageBox::Cancel, "Cancelar");
      if (msgRemota.exec() == QMessageBox::Ok) {
        DatosOnlineArticulo online = baseDatos::extraerDatosOnline(registroRemoto);
        base.insertarArticulo(QSqlDatabase::database(conf->getConexionLocal()),
                              datos, &online);
        recargarTabla();
        emit on_lineEditCod_returnPressed();
        return;
      }
      // El usuario canceló: procedemos normalmente
      return;
    }
  }

  // 3) No se encontró en ningún sitio → aviso y continuar normalmente
  QMessageBox msgNoEnc(this);
  msgNoEnc.setWindowTitle("Artículo no encontrado");
  msgNoEnc.setText("NO SE ENCUENTRA EL ARTÍCULO");
  msgNoEnc.setInformativeText("No se ha encontrado el producto ni en la nube "
                              "ni en tiendas conectadas.");
  msgNoEnc.setStandardButtons(QMessageBox::Ok);
  msgNoEnc.exec();
  return;
}

void Articulos::on_pushButtonBuscarFamilia_clicked() {
  Familias familia(this);
  familia.exec();
  if (familia.result() > 0) {
    ui->lineEditCodFamila->setText(familia.resultado);
  }
}

void Articulos::on_pushButtonBuscarFabricante_clicked() {
  Fabricantes fab(this);
  fab.exec();
  if (fab.result() > 0) {
    ui->lineEditCodFabricante->setText(fab.resultado);
  }
}

void Articulos::on_pushButtonEtiqueta_clicked() {
  QString cod = ui->lineEditCod->text();
  if (!cod.isEmpty()) {
    base.insertarEtiqueta(conf->getConexionLocal(), cod);
    QMessageBox::information(this, "Etiqueta", "Etiqueta creada");
  }
}

void Articulos::on_pushButtonCambiarCodigo_clicked() {
  QString oldCod = ui->lineEditCod->text();
  if (oldCod.isEmpty()) {
    return;
  }

  QString descripcion = ui->lineEditDesc->text();

  DialogCambioCodigo dialog(oldCod, descripcion, listaConexionesRemotas, this);
  if (dialog.exec() != QDialog::Accepted) {
    return;
  }

  QString newCod = dialog.getNuevoCodigo();
  if (newCod.isEmpty()) {
    return;
  }

  if (newCod == oldCod) {
    QMessageBox::warning(this, tr("Atención"),
                         tr("El nuevo código es idéntico al actual."));
    return;
  }

  // Validar que el nuevo código no existe localmente
  if (base.existeDatoEnTabla(QSqlDatabase::database(conf->getConexionLocal()),
                             "articulos", "cod", newCod)) {
    QMessageBox::warning(
        this, tr("Error"),
        tr("El código introducido ya existe en la base de datos."));
    return;
  }

  // --- Validar existencia en la Nube ---
  bool existeNube = base.existeArticuloEnNube(newCod);
  DialogCompararArticulos::Resultado eleccion =
      DialogCompararArticulos::Cancelar;

  if (existeNube) {
    QSqlRecord recordNube = base.getArticuloNube(newCod);
    QSqlRecord recordLocal;
    QSqlQuery qLocal(QSqlDatabase::database(conf->getConexionLocal()));
    qLocal.prepare("SELECT * FROM articulos WHERE cod = ?");
    qLocal.addBindValue(oldCod);
    if (qLocal.exec() && qLocal.next())
      recordLocal = qLocal.record();

    DialogCompararArticulos dialog(recordLocal, recordNube, this);
    if (dialog.exec() == QDialog::Accepted) {
      eleccion = dialog.getResultado();
    } else {
      return; // Cancelar
    }
  }

  // Si no existe en nube o el usuario decidió continuar tras ver el conflicto
  if (!existeNube) {
    QMessageBox::StandardButton reply;
    reply = QMessageBox::question(
        this, tr("Confirmar"),
        tr("¿Está seguro de que desea cambiar el código de '%1' a '%2'?\n\n"
           "Este cambio realizará las siguientes acciones:\n"
           "1. Migrará TODO el historial local (ventas, stock, pedidos) al "
           "nuevo "
           "código.\n"
           "2. El código anterior seguiría activo en la nube y otras tiendas.\n"
           "3. El nuevo código aparecerá en la nube tras la sincronización.")
            .arg(oldCod, newCod),
        QMessageBox::Yes | QMessageBox::No);

    if (reply != QMessageBox::Yes) {
      return;
    }
  }

  // --- Ejecutar el cambio ---
  if (base.propagarCambioCodigoArticulo(oldCod, newCod)) {
    // Si hubo conflicto y se eligió usar datos de la nube, actualizar ahora el
    // local
    if (existeNube && eleccion == DialogCompararArticulos::UsarNube) {
      QSqlRecord recordNube = base.getArticuloNube(newCod);
      base.actualizarArticuloDesdeRecord(newCod, recordNube);
    }

    QMessageBox::information(
        this, tr("Éxito"),
        tr("El código ha sido cambiado correctamente localmente.\n"
           "El proceso ha terminado exitosamente."));
    recargarTabla();
    // Buscar el nuevo registro para posicionar el cursor
    for (int i = 0;; ++i) {
      if (i >= modeloTabla->rowCount()) {
        if (!modeloTabla->canFetchMore()) break;
        modeloTabla->fetchMore();
        if (i >= modeloTabla->rowCount()) break;
      }
      if (modeloTabla->record(i).value("cod").toString() == newCod) {
        if (mapper) mapper->setCurrentIndex(i);
        refrescarBotones(i);
        break;
      }
    }
  } else {
    QMessageBox::critical(
        this, tr("Error"),
        tr("No se pudo completar el cambio de código. La operación ha sido "
           "revertida para proteger la integridad de los datos."));
  }
}

void Articulos::on_pushButtonNuevo_clicked() {
  // Comprobar que el campo del código no esté vacío al intentar crear un nuevo artículo
  QString cod = ui->lineEditCod->text().trimmed();
  if (cod.isEmpty()) {
    QMessageBox::warning(this, tr("ATENCIÓN"),
                         tr("No se puede crear un artículo sin código. Por favor, introduzca un código de artículo válido."));
    ui->lineEditCod->setFocus();
    return;
  }

  QSqlRecord registroExistente =
      base.consulta_producto(conf->getConexionLocal(), cod);
  if (!registroExistente.isEmpty()) {
    QMessageBox::warning(this, tr("ATENCION"), tr("El registro ya existe"));
    return;
  }

  // Validar fechas de oferta online si están activadas
  if (!validarFechasOfertaOnline()) {
    return;
  }

  QStringList datos = recogerDatosFormulario();
  DatosOnlineArticulo datosOnline = recogerDatosOnlineFormulario();
  const bool creado = base.insertarArticulo(
      QSqlDatabase::database(conf->getConexionLocal()), datos, &datosOnline);
  if (creado) {
    QMessageBox::information(this, "Éxito", "Artículo creado correctamente.");
  } else {
    QMessageBox::critical(
        this, "Error",
        "No se ha podido crear el artículo. Verifique los datos obligatorios.");
  }
  recargarTabla();
  if (creado) {
    if (auto *sm = SyncManager::instance()) {
      sm->sincronizar();
    }
    sincronizarArticuloConWooCommerce(cod, datosOnline, true);
  }
}

void Articulos::on_radioButtonVentasDia_clicked() { cargarVentas(); }

void Articulos::on_radioButtonVentasMes_clicked() { cargarVentas(); }

void Articulos::on_radioButtonVentasAno_clicked() { cargarVentas(); }

void Articulos::on_radioButtonFacturas_clicked() {
  cargarCompras();
  const bool puedeVerDoc = conf && conf->permisos() &&
                           (conf->permisos()->tiene("facturas") ||
                            conf->permisos()->tiene("albaranes"));
  ui->pushButtonVerFactura->setEnabled(puedeVerDoc);
  ui->pushButtonCambiarProveedor->setEnabled(
      conf && conf->permisos() && conf->permisos()->tiene("facturas.editar"));
}

void Articulos::on_radioButtonMeses_clicked() {
  cargarCompras();
  ui->pushButtonVerFactura->setEnabled(false);
  ui->pushButtonCambiarProveedor->setEnabled(false);
}

void Articulos::on_radioButtonAnos_clicked() {
  cargarCompras();
  ui->pushButtonVerFactura->setEnabled(false);
  ui->pushButtonCambiarProveedor->setEnabled(false);
}

void Articulos::on_radioButtonProveedores_clicked() {
  cargarCompras();
  ui->pushButtonVerFactura->setEnabled(false);
  ui->pushButtonCambiarProveedor->setEnabled(false);
}

void Articulos::on_pushButtonVer_clicked() {
  Stock stock(ui->lineEditCod->text(), &base, this);
  stock.exec();
}

void Articulos::on_pushButtonAnadir_clicked() {
  const QString cod = ui->lineEditCod->text().trimmed();
  const QString aux = ui->lineEditAux->text().trimmed();

  // Verificar que exista un código de artículo antes de asociarle un código auxiliar
  if (cod.isEmpty()) {
    QMessageBox::warning(this, tr("ATENCIÓN"),
                         tr("No se puede añadir un código auxiliar si el artículo no tiene código."));
    ui->lineEditCod->setFocus();
    return;
  }

  if (aux.isEmpty()) {
    ui->lineEditAux->setFocus();
    return;
  }

  if (aux == cod) {
    QMessageBox::warning(this, tr("ATENCIÓN"),
                         tr("El código auxiliar no puede coincidir con el código principal del artículo."));
    ui->lineEditAux->setFocus();
    return;
  }

  QSqlDatabase db = QSqlDatabase::database(conf->getConexionLocal());

  // Asegurar que el artículo principal existe en BD antes de vincularle auxiliares
  QSqlQuery qExisteArt(db);
  qExisteArt.prepare("SELECT 1 FROM articulos WHERE cod = ? LIMIT 1");
  qExisteArt.addBindValue(cod);
  if (!qExisteArt.exec() || !qExisteArt.first()) {
    QMessageBox::warning(this, tr("ATENCIÓN"),
                         tr("Guarde primero el artículo antes de añadirle códigos auxiliares."));
    return;
  }

  // Evitar que un código auxiliar coincida con el código principal de otro producto
  QSqlQuery qEsPrincipal(db);
  qEsPrincipal.prepare("SELECT descripcion FROM articulos WHERE cod = ? LIMIT 1");
  qEsPrincipal.addBindValue(aux);
  if (qEsPrincipal.exec() && qEsPrincipal.first()) {
    QMessageBox::warning(
        this, tr("ATENCIÓN"),
        tr("El código '%1' ya es el código principal del artículo:\n%2")
            .arg(aux, qEsPrincipal.value(0).toString()));
    ui->lineEditAux->setFocus();
    return;
  }

  // Comprobar si este código auxiliar ya está registrado en codaux
  QSqlQuery qDup(db);
  qDup.prepare("SELECT cod FROM codaux WHERE aux = ? LIMIT 1");
  qDup.addBindValue(aux);
  if (qDup.exec() && qDup.first()) {
    const QString codExistente = qDup.value(0).toString().trimmed();
    if (codExistente == cod) {
      QMessageBox::information(this, tr("Aviso"),
                               tr("Este código auxiliar ya está asignado a este producto."));
      ui->lineEditAux->clear();
    } else {
      QMessageBox::warning(
          this, tr("ATENCIÓN"),
          tr("El código auxiliar '%1' ya está asignado al artículo '%2'.")
              .arg(aux, codExistente));
    }
    ui->lineEditAux->setFocus();
    return;
  }

  // Inserción explícita con id_tienda_origen para que se propague limpiamente por SyncManager
  QSqlQuery qIns(db);
  qIns.prepare("INSERT INTO codaux (cod, aux, id_tienda_origen) VALUES (?, ?, ?)");
  qIns.addBindValue(cod);
  qIns.addBindValue(aux);
  qIns.addBindValue(conf->getIdTienda());
  if (!qIns.exec()) {
    QMessageBox::warning(this, tr("Error"),
                         tr("No se pudo guardar el código auxiliar:\n%1")
                             .arg(qIns.lastError().text()));
    return;
  }

  ui->lineEditAux->clear();
  cargarCodAux();
  ui->lineEditAux->setFocus();
}

void Articulos::on_pushButtonAnadirAPedido_clicked() {
  QString cod = ui->lineEditCod->text();
  if (cod.isEmpty()) {
    QMessageBox::warning(this, "Aviso",
                         "No hay ningún artículo seleccionado para añadir.");
    return;
  }
  DialogAnadirAPedido *dialogo = new DialogAnadirAPedido(cod, this);
  dialogo->exec();
  delete dialogo;
}

/**
 * @brief Abre el diálogo para añadir el producto actual a la lista de salidas de mercancía / traspasos.
 */
void Articulos::on_pushButtonAnadirASalidas_clicked() {
  QString cod = ui->lineEditCod->text().trimmed();
  if (cod.isEmpty()) {
    QMessageBox::warning(this, tr("Aviso"),
                         tr("No hay ningún artículo seleccionado para añadir a salidas."));
    return;
  }
  DialogAnadirASalidas *dialogo = new DialogAnadirASalidas(cod, this);
  dialogo->exec();
  delete dialogo;
}

// Slot para consultar la trazabilidad completa del producto seleccionado (compras, entradas y salidas)
void Articulos::on_pushButtonTrazabilidad_clicked() {
  QString cod = ui->lineEditCod->text();
  if (cod.isEmpty()) {
    QMessageBox::warning(this, tr("Atención"),
                         tr("Debe seleccionar un artículo para consultar su trazabilidad."));
    return;
  }
  QString desc = ui->lineEditDesc->text();
  DialogTrazabilidad dialog(cod, desc, this);
  dialog.exec();
}

void Articulos::on_pushButtonEliminar_clicked() {
  if (!modeloAux) {
    return;
  }

  const QModelIndex idx = ui->tableViewAux->currentIndex();
  if (!idx.isValid()) {
    QMessageBox::information(this, tr("Aviso"),
                             tr("Seleccione primero el código auxiliar que desea eliminar."));
    return;
  }

  const QSqlRecord rec = modeloAux->record(idx.row());
  const QString cod = rec.value("cod").toString().trimmed();
  const QString aux = rec.value("aux").toString().trimmed();
  if (aux.isEmpty()) {
    return;
  }

  // Borrado explícito por (aux, cod) para disparar el trigger por clave natural 'aux'
  QSqlQuery qDel(QSqlDatabase::database(conf->getConexionLocal()));
  qDel.prepare("DELETE FROM codaux WHERE aux = ? AND cod = ?");
  qDel.addBindValue(aux);
  qDel.addBindValue(cod);
  if (!qDel.exec()) {
    QMessageBox::warning(this, tr("Error"),
                         tr("No se pudo eliminar el código auxiliar:\n%1")
                             .arg(qDel.lastError().text()));
    return;
  }

  cargarCodAux();
}

void Articulos::on_tableViewCompras_clicked(const QModelIndex &index) {
  // Si estamos viendo un listado de facturas (vista normal o detalle de un
  if (!modeloCompras) return;

  // Si estamos en la vista de Facturas (o en la vista resumen agrupada por
  // proveedor) En ambos casos, columna 0 es nDocumento y columna 1 es
  // idProveedor
  if (ui->radioButtonFacturas->isChecked() ||
      (ui->radioButtonProveedores->isChecked() &&
       modeloCompras->columnCount() > 5)) {
    QModelIndex indice = modeloCompras->index(index.row(), 1);
    idProveedor = modeloCompras->data(indice, Qt::EditRole).toString();
    ui->labelProveedor->setText(
        base.nombreProveedor(idProveedor, conf->getConexionLocal()));

    indice = modeloCompras->index(index.row(), 0);
    nFactura = modeloCompras->data(indice, Qt::EditRole).toString();

    const bool puedeVerDoc = conf && conf->permisos() &&
                             (conf->permisos()->tiene("facturas") ||
                              conf->permisos()->tiene("albaranes"));
    ui->pushButtonVerFactura->setEnabled(puedeVerDoc);
    ui->pushButtonCambiarProveedor->setEnabled(
        conf && conf->permisos() && conf->permisos()->tiene("facturas.editar"));
    return; // Salimos para no procesar el drill-down
  }

  // Si estamos en la vista de Proveedores (resumen), al pinchar mostramos el
  // detalle de ese proveedor
  if (ui->radioButtonProveedores->isChecked() &&
      modeloCompras->columnCount() <= 5) {
    QModelIndex indiceId = modeloCompras->index(index.row(), 0);
    QString idProv = modeloCompras->data(indiceId, Qt::EditRole).toString();
    QString nombreProv =
        modeloCompras->data(modeloCompras->index(index.row(), 1), Qt::EditRole)
            .toString();

    ui->labelProveedor->setText("Detalle de compras: " + nombreProv);

    // Cargamos el detalle específico para este proveedor, calculando el neto
    // por línea (Año actual y anterior) mediante consulta parametrizada
    QSqlQuery qCompras(QSqlDatabase::database(conf->getConexionLocal()));
    qCompras.prepare(
        "SELECT lp.nDocumento as 'Nº Factura', p.idProveedor as 'Cód Prov', lp.cantidad as 'Uds', "
        "lp.bonificacion as 'Bonif', "
        "lp.costo as 'Bruto', lp.descuento1 as '% Desc L', p.descuento as '% Desc P', "
        "ROUND((lp.costo * (1 - COALESCE(lp.descuento1, 0)/100) * "
        "(1 - COALESCE(p.descuento, 0)/100) * "
        "(1 + i.porcentaje/100 + i.recargo/100) * "
        "lp.cantidad) / (lp.cantidad + lp.bonificacion), 2) as 'Neto + IVA + RE', "
        "DATE_FORMAT(p.fechaPedido, '%Y-%m-%d') as 'Fecha' "
        "FROM lineaspedido lp "
        "JOIN pedidos p ON lp.nDocumento = p.npedido "
        "LEFT JOIN impuestos i ON i.porcentaje = lp.tipoIva "
        "WHERE lp.cod = ? AND p.idProveedor = ? "
        "AND YEAR(p.fechaPedido) >= YEAR(CURDATE()) - 1 "
        "ORDER BY p.fechaPedido DESC");
    qCompras.bindValue(0, ui->lineEditCod->text().trimmed());
    qCompras.bindValue(1, idProv);
    qCompras.exec();
    modeloCompras->setQuery(std::move(qCompras));

    ui->tableViewCompras->setModel(modeloCompras);
    ui->tableViewCompras->resizeColumnsToContents();
    // En esta vista detalle, habilitamos ver la factura y cambiar proveedor según permisos
    const bool puedeVerDoc = conf && conf->permisos() &&
                             (conf->permisos()->tiene("facturas") ||
                              conf->permisos()->tiene("albaranes"));
    ui->pushButtonVerFactura->setEnabled(puedeVerDoc);
    ui->pushButtonCambiarProveedor->setEnabled(
        conf && conf->permisos() && conf->permisos()->tiene("facturas.editar"));
  }
}

void Articulos::mostrarFoto() {
  // Si hay un diálogo modal activo (p. ej. Articulos abierto con exec()),
  // abrir VisorImagenes también en modal para evitar que quede bloqueado.
  if (QApplication::activeModalWidget() != nullptr) {
    VisorImagenes visor(ui->lineEditFoto->text(), this);
    visor.setWindowState(Qt::WindowMaximized);
    visor.exec();
    return;
  }

  VisorImagenes *visor = new VisorImagenes(ui->lineEditFoto->text(), this);
  visor->setAttribute(Qt::WA_DeleteOnClose);
  visor->showMaximized();
}

void Articulos::on_pushButtonVerFactura_clicked() {
  if (nFactura.isEmpty()) {
    QMessageBox::information(
        this, tr("No hay factura seleccionada"),
        tr("Seleccione una factura antes de usar esta opcion"));
    return;
  }
  QStringList datos;
  imprimirFacturaProveedor facturaHtml(conf->getConexionLocal(), datos,
                                       nFactura);
}

/**
 * @brief Permite a los administradores cambiar el proveedor asignado a la factura seleccionada.
 */
void Articulos::on_pushButtonCambiarProveedor_clicked() {
  // Restricción controlada mediante el permiso granular facturas.editar (solo rol 0 por defecto)
  if (!conf || !conf->permisos() || !conf->permisos()->tiene("facturas.editar")) {
    QMessageBox::warning(this, tr("Acceso denegado"),
                         tr("No tiene permiso para cambiar el proveedor de una factura o documento."));
    return;
  }

  if (nFactura.isEmpty()) {
    QMessageBox::information(this, tr("No hay factura seleccionada"),
                            tr("Seleccione una factura de la lista antes de cambiar su proveedor."));
    return;
  }

  QString nombreActual = base.nombreProveedor(idProveedor, conf->getConexionLocal());
  DialogCambiarProveedor dialog(nFactura, nombreActual, this);
  if (dialog.exec() == QDialog::Accepted) {
    QString idNuevo = dialog.getIdProveedorNuevo();
    QString nombreNuevo = dialog.getNombreProveedorNuevo();

    if (base.cambiarProveedorFactura(conf->getConexionLocal(), nFactura, idProveedor, idNuevo)) {
      QMessageBox::information(this, tr("Proveedor actualizado"),
                               tr("Se ha actualizado correctamente el proveedor del documento '%1' a '%2'.")
                                   .arg(nFactura, nombreNuevo));
      idProveedor = idNuevo;
      ui->labelProveedor->setText(nombreNuevo);
      cargarCompras();
    } else {
      QMessageBox::critical(this, tr("Error"),
                            tr("No se pudo actualizar el proveedor en la base de datos."));
    }
  }
}

void Articulos::on_checkBoxRemoto_stateChanged(int arg1) {
  Q_UNUSED(arg1);
  if (mapper) refrescarBotones(mapper->currentIndex());
}

void Articulos::on_treeWidgetStockTiendas_itemDoubleClicked(
    QTreeWidgetItem *item, int column) {
  Q_UNUSED(column);
  if (!item) {
    return;
  }

  QTreeWidgetItem *raiz = item->parent() ? item->parent() : item;
  const int idTienda = raiz->data(0, Qt::UserRole).toInt();
  QString baseDatosRemota = raiz->data(0, Qt::UserRole + 1).toString();
  if (baseDatosRemota.isEmpty()) {
    baseDatosRemota = raiz->text(0);
  }

  // open=false para evitar bloqueos si la tienda fue cargada desde la Nube
  QSqlDatabase dbRemota = QSqlDatabase::contains(baseDatosRemota)
                              ? QSqlDatabase::database(baseDatosRemota, false)
                              : QSqlDatabase();

  // Si hay un diálogo modal activo (p. ej. Articulos abierto desde un listado
  // con exec()), apilar el histórico remoto como modal para evitar bloqueos de eventos.
  if (QApplication::activeModalWidget() != nullptr) {
    comprasVentasRemoto cvrDialog(dbRemota, ui->lineEditCod->text(), idTienda,
                                  baseDatosRemota, this);
    cvrDialog.exec();
    return;
  }

  comprasVentasRemoto *cvrWidget = new comprasVentasRemoto(
      dbRemota, ui->lineEditCod->text(), idTienda, baseDatosRemota, this);
  cvrWidget->setAttribute(Qt::WA_DeleteOnClose);
  cvrWidget->show();
}

void Articulos::on_pushButtonHistorialPrecios_clicked() {
  QString codArticulo = ui->lineEditCod->text();
  if (codArticulo.isEmpty()) {
    QMessageBox::warning(
        this, tr("Atención"),
        tr("Debe seleccionar un artículo para ver su historial de precios."));
    return;
  }

  HistorialPrecios dialog(codArticulo, this);
  dialog.exec();
}

void Articulos::on_pushButtonPublicarWooCommerce_clicked() {
  // Comprobación defensiva: publicación en WooCommerce solo con permiso tienda_online
  if (!conf || !conf->permisos() ||
      !conf->permisos()->tiene("tienda_online")) {
    QMessageBox::warning(
        this, tr("Permiso denegado"),
        tr("De momento, la Tienda Online solo está disponible para administradores."));
    return;
  }
  const QString cod = ui->lineEditCod->text().trimmed();
  if (cod.isEmpty()) {
    QMessageBox::warning(this, tr("WooCommerce"),
                         tr("Selecciona primero un artículo válido."));
    return;
  }
  if (!validarFechasOfertaOnline())
    return;

  const bool regenerarFicha =
      ui->checkBoxRegenerarFichaWeb &&
      ui->checkBoxRegenerarFichaWeb->isChecked();
  sincronizarArticuloConWooCommerce(cod, recogerDatosOnlineFormulario(), false,
                                    regenerarFicha);
}

void Articulos::sincronizarArticuloConWooCommerce(
    const QString &cod, const DatosOnlineArticulo &online, bool silencioso,
    bool regenerarFichaCompleta) {
  // No realizar ninguna sincronización con WooCommerce sin permiso tienda_online
  if (!conf || !conf->permisos() || !conf->permisos()->tiene("tienda_online"))
    return;

  if (cod.trimmed().isEmpty())
    return;

  const WooCommerceConfig cfg = WooCommerceClient::cargarConfiguracion();
  if (!cfg.habilitado || !cfg.tieneCredenciales()) {
    if (!silencioso) {
      QMessageBox::information(
          this, tr("WooCommerce"),
          tr("Activa la integración y configura las claves API en Configuración → WooCommerce."));
    }
    return;
  }

  if (silencioso) {
    if (!cfg.syncAutoAlGuardar)
      return;
    if (cfg.soloPuestoPrincipal && conf && !conf->esPuestoPrincipal())
      return;
  }

  if (!m_wcClient) {
    m_wcClient = new WooCommerceClient(cfg, this);
  } else {
    m_wcClient->setConfiguracion(cfg);
  }

  QSqlDatabase dbLoc = QSqlDatabase::database(conf->getConexionLocal());
  if (!dbLoc.isValid() || !dbLoc.isOpen()) {
    if (!silencioso) {
      QMessageBox::warning(this, tr("WooCommerce"),
                           tr("La base de datos local no está disponible."));
    }
    return;
  }

  QString descTpv = ui->lineEditDesc->text().trimmed();
  QString notas = ui->textEditNotas->toHtml();
  QString pvpStr = ui->lineEditPvp->text().trimmed();
  pvpStr.replace(',', '.');
  double pvp = pvpStr.toDouble();
  int iva = 10;
  int stockOrigen = base.sumarStockArticulo(cod, conf->getConexionLocal()).toInt();
  int familiaId = ui->lineEditCodFamila->text().trimmed().toInt();
  int wcCategoryId = 0;
  QString fabricanteNombre;
  QString updatedAtStr;
  QString formato;
  double cantFormato = 0.0;
  QString fotoBd;
  int wcIdActual = online.wcProductId;
  int wcMediaIdActual = online.wcMediaId;
  QString wcMediaHashActual = online.wcMediaHash.trimmed();

  QSqlQuery qArt(dbLoc);
  qArt.prepare(
      "SELECT a.descripcion, a.notas, a.pvp, a.iva, a.familia, f.wc_category_id, "
      "fab.nombre, a.updated_at, a.foto, a.wc_product_id, a.wc_media_id, "
      "a.wc_media_hash, a.formato, a.cantformato "
      "FROM articulos a "
      "LEFT JOIN familias f ON a.familia = f.id "
      "LEFT JOIN fabricantes fab ON a.fabricante = fab.id "
      "WHERE a.cod = ? LIMIT 1");
  qArt.addBindValue(cod);
  if (qArt.exec() && qArt.first()) {
    descTpv = qArt.value(0).toString().trimmed();
    notas = qArt.value(1).toString();
    if (!conf || !conf->getUsarPreciosLocales()) {
      pvp = qArt.value(2).toDouble();
    }
    iva = qArt.value(3).toInt();
    familiaId = qArt.value(4).toInt();
    wcCategoryId = qArt.value(5).toInt();
    fabricanteNombre = qArt.value(6).toString().trimmed();
    const QDateTime dt = qArt.value(7).toDateTime();
    if (dt.isValid())
      updatedAtStr = dt.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    fotoBd = qArt.value(8).toString().trimmed();
    if (wcIdActual <= 0 && !qArt.value(9).isNull())
      wcIdActual = qArt.value(9).toInt();
    if (wcMediaIdActual <= 0 && !qArt.value(10).isNull())
      wcMediaIdActual = qArt.value(10).toInt();
    if (wcMediaHashActual.isEmpty() && !qArt.value(11).isNull())
      wcMediaHashActual = qArt.value(11).toString().trimmed();
    formato = qArt.value(12).toString().trimmed();
    cantFormato = qArt.value(13).toDouble();
  }

  // En modo automático: permitir si está disponible online o si debe pasar a borrador.
  // No tocar imágenes web en sincronizaciones rutinarias automáticas.
  if (silencioso) {
    const bool debePasarABorrador =
        (!online.disponibleOnline && cfg.ocultarSiNoDisponible &&
         wcIdActual > 0);
    if (!online.disponibleOnline && !debePasarABorrador)
      return;
  }

  // Resolver la imagen local y calcular su huella SHA-256 (detecta cambios aunque conserve el nombre)
  const QString rutaFotoLocal =
      fotoBd.isEmpty() ? QString() : base.resolverRutaImagen(fotoBd);
  const QString hashLocal =
      (!rutaFotoLocal.isEmpty() && QFile::exists(rutaFotoLocal))
          ? baseDatos::calcularSha256Archivo(rutaFotoLocal)
          : QString();
  const bool fotoBdSinArchivoLocal = (!fotoBd.isEmpty() && hashLocal.isEmpty());

  if (cfg.origenStock == QLatin1String("nube_total")) {
    QSqlDatabase dbNube = base.obtenerConexionNube();
    if (dbNube.isValid() && dbNube.isOpen()) {
      QSqlQuery qSt(dbNube);
      qSt.prepare("SELECT COALESCE(SUM(cantidad), 0) FROM stock_tiendas_nube WHERE cod = ?");
      qSt.addBindValue(cod);
      if (qSt.exec() && qSt.next()) {
        stockOrigen = qSt.value(0).toInt();
      }
    }
  }

  const int stockWeb = qMax(0, stockOrigen - online.stockMinimoOnline);
  const bool publicar = online.disponibleOnline;
  const bool esActualizacionInicialRutinaria =
      (wcIdActual > 0 && !regenerarFichaCompleta);
  const QString unitMeasurePrev =
      WooCommerceClient::calcularUnitPricingMeasure(formato, cantFormato, descTpv);

  if (!silencioso) {
    const QString accionTxt =
        (wcIdActual > 0)
            ? (regenerarFichaCompleta
                   ? tr("regenerar ficha completa del producto WC #%1").arg(wcIdActual)
                   : tr("actualizar (modo rutinario) el producto WC #%1").arg(wcIdActual))
            : tr("buscar por SKU '%1' o crear el producto en WooCommerce").arg(cod);

    QString infoImagen;
    if (esActualizacionInicialRutinaria) {
      infoImagen = tr("No se modificará (actualización rutinaria; marca 'Regenerar ficha completa' para cambiarla).");
    } else if (fotoBd.isEmpty()) {
      infoImagen = (wcIdActual > 0 && wcMediaIdActual > 0)
                       ? tr("Sin foto en TPV → se quitará la imagen en la web.")
                       : tr("Sin foto en TPV.");
    } else if (fotoBdSinArchivoLocal) {
      infoImagen = tr("La foto '%1' no está en este equipo → se conservará la imagen de la web.").arg(fotoBd);
    } else if (wcMediaIdActual > 0 && wcMediaHashActual == hashLocal) {
      infoImagen = tr("Foto sin cambios (ID medio #%1).").arg(wcMediaIdActual);
    } else if (!cfg.tieneCredencialesWpMedia()) {
      infoImagen = tr("Faltan credenciales de Medios WordPress → se conservará la imagen actual de la web.");
    } else {
      infoImagen = tr("Foto nueva o modificada → se subirá a WordPress y se enlazará al producto.");
    }

    // Validaciones preventivas de normativa UE y Google Merchant Center en modo completo
    QStringList avisosNormativos;
    if (!esActualizacionInicialRutinaria) {
      if (wcCategoryId <= 0) {
        avisosNormativos
            << tr("• Categoría WooCommerce sin asignar: es obligatoria para que el tema muestre el aviso legal RD 1487/2009 solo en complementos alimenticios.");
      }
      const QString descCruda = online.descripcionOnline.trimmed().isEmpty()
                                    ? notas
                                    : online.descripcionOnline;
      const QStringList terminosProh =
          WooCommerceClient::detectarTerminosProhibidosUe(descCruda);
      if (!terminosProh.isEmpty()) {
        avisosNormativos
            << tr("• Posibles términos terapéuticos prohibidos UE (fuera de Precauciones): %1")
                   .arg(terminosProh.join(QStringLiteral(", ")));
      }
      if (!fotoBdSinArchivoLocal && !rutaFotoLocal.isEmpty() &&
          QFile::exists(rutaFotoLocal)) {
        const InfoResolucionImagen infoRes =
            WooCommerceClient::verificarResolucionImagen(rutaFotoLocal);
        if (infoRes.valida && !infoRes.cumpleRecomendadoGmc) {
          avisosNormativos << tr("• Imagen: %1").arg(infoRes.aviso);
        }
      }
    }

    const QString bloqueAvisos =
        avisosNormativos.isEmpty()
            ? QString()
            : tr("\n\nAvisos de cumplimiento / Google Merchant Center:\n%1")
                  .arg(avisosNormativos.join(QLatin1Char('\n')));

    const QString resumenAlcance =
        esActualizacionInicialRutinaria
            ? tr("Modo rutinario: solo se enviarán precio, stock, estado/visibilidad, GTIN y precio por unidad%1.\n"
                 "NO se sobrescribirá la descripción ni la imagen destacada de la web.")
                  .arg(unitMeasurePrev.isEmpty()
                           ? QString()
                           : QStringLiteral(" (%1)").arg(unitMeasurePrev))
            : tr("Se enviará la ficha completa (incluyendo descripción, categoría, marca, GTIN y precio por unidad%1).")
                  .arg(unitMeasurePrev.isEmpty()
                           ? QString()
                           : QStringLiteral(" (%1)").arg(unitMeasurePrev));

    if (QMessageBox::question(
            this, tr("Publicar en WooCommerce"),
            tr("Se va a %1:\n\n"
               "• Estado: %2\n"
               "• Stock web: %3 uds. (%4)\n"
               "• Imagen: %5\n\n"
               "%6%7\n\n"
               "Recuerda guardar la ficha si has hecho cambios locales antes de publicar.\n¿Continuar?")
                .arg(accionTxt, publicar ? tr("Publicado") : tr("Borrador"))
                .arg(stockWeb)
                .arg(cfg.origenStock == QLatin1String("nube_total") ? tr("Nube") : tr("Local"),
                     infoImagen, resumenAlcance, bloqueAvisos),
            QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes) {
      return;
    }
  }

  if (!silencioso) {
    ui->pushButtonPublicarWooCommerce->setEnabled(false);
  }
  if (ui->labelEstadoWcArticulo) {
    ui->labelEstadoWcArticulo->setText(tr("⏳ Sincronizando con WooCommerce..."));
  }

  QPointer<Articulos> self(this);
  // Estado mutable compartido para poder recuperarse de un wc_product_id obsoleto
  // (error woocommerce_rest_product_invalid_id) sin entrar en bucle de reintentos.
  auto wcMediaIdRef = std::make_shared<int>(wcMediaIdActual);
  auto wcMediaHashRef = std::make_shared<QString>(wcMediaHashActual);
  auto yaReintentoIdInvalido = std::make_shared<bool>(false);
  auto buscarPorSkuYResolver =
      std::make_shared<std::function<void(const QString &)>>();

  auto esProductoInvalidoWoo = [](const WooCommerceRespuesta &resp) {
    // WooCommerce devuelve HTTP 404 en GET /products/{id} y HTTP 400 en PUT /products/{id}
    // cuando el ID no existe o fue borrado, ambos con el código woocommerce_rest_product_invalid_id.
    return (resp.httpStatus == 400 || resp.httpStatus == 404) &&
           resp.error.contains(
               QStringLiteral("woocommerce_rest_product_invalid_id"),
               Qt::CaseInsensitive);
  };

  auto limpiarEnlaceObsoleto = [self, cod, wcMediaIdRef, wcMediaHashRef]() {
    *wcMediaIdRef = 0;
    wcMediaHashRef->clear();

    if (self && self->ui->lineEditCod->text().trimmed() == cod) {
      self->m_wcProductIdActual = 0;
      self->m_wcMediaIdActual = 0;
      self->m_wcMediaHashActual.clear();
    }

    if (!conf)
      return;
    QSqlDatabase dbClear = QSqlDatabase::database(conf->getConexionLocal());
    if (!dbClear.isValid() || !dbClear.isOpen())
      return;

    QSqlQuery qClear(dbClear);
    qClear.prepare(QStringLiteral(
        "UPDATE articulos "
        "SET wc_product_id = NULL, wc_media_id = NULL, wc_media_hash = NULL "
        "WHERE cod = ?"));
    qClear.addBindValue(cod);
    if (!qClear.exec()) {
      qWarning() << "No se pudo limpiar el enlace WooCommerce obsoleto para"
                 << cod << ":" << qClear.lastError().text();
    }
  };

  auto manejarIdInvalido = [self, cod, silencioso, yaReintentoIdInvalido,
                            limpiarEnlaceObsoleto,
                            buscarPorSkuYResolver](int idObsoleto) {
    *yaReintentoIdInvalido = true;
    qWarning() << "El producto WC #" << idObsoleto << "para el artículo" << cod
               << "no existe en WooCommerce (woocommerce_rest_product_invalid_id)."
               << "Se limpia el enlace obsoleto.";
    limpiarEnlaceObsoleto();

    if (!self)
      return;

    // Diferir al siguiente ciclo del bucle de eventos para evitar abrir un QMessageBox
    // dentro del callback de red (bucle de eventos anidado).
    QTimer::singleShot(0, self, [self, cod, idObsoleto, silencioso,
                                 buscarPorSkuYResolver]() {
      if (!self || !self->ui)
        return;

      const bool esArticuloVisible =
          (self->ui->lineEditCod->text().trimmed() == cod);

      if (!silencioso) {
        const auto respuesta = QMessageBox::question(
            self, tr("Producto no encontrado en WooCommerce"),
            tr("El producto WooCommerce #%1 ya no existe en la tienda online "
               "(ID no válido).\n\n"
               "Se ha limpiado el enlace antiguo en este equipo.\n"
               "¿Deseas buscar el artículo por SKU '%2' o crearlo de nuevo ahora?")
                .arg(idObsoleto)
                .arg(cod),
            QMessageBox::Yes | QMessageBox::No);
        if (!self || !self->ui)
          return;
        if (respuesta != QMessageBox::Yes) {
          if (self->ui->pushButtonPublicarWooCommerce) {
            self->ui->pushButtonPublicarWooCommerce->setEnabled(true);
          }
          if (esArticuloVisible && self->ui->labelEstadoWcArticulo) {
            self->ui->labelEstadoWcArticulo->setText(
                tr("Sin enlazar en WooCommerce (ID #%1 obsoleto limpiado)")
                    .arg(idObsoleto));
          }
          if (auto *sm = SyncManager::instance()) {
            sm->sincronizar();
          }
          return;
        }
      }

      if (esArticuloVisible && self->ui->labelEstadoWcArticulo) {
        self->ui->labelEstadoWcArticulo->setText(
            tr("⏳ ID #%1 no válido; buscando por SKU '%2'...")
                .arg(idObsoleto)
                .arg(cod));
      }

      if (*buscarPorSkuYResolver) {
        (*buscarPorSkuYResolver)(
            tr("ID anterior #%1 obsoleto").arg(idObsoleto));
      }
    });
  };

  auto construirBody = [cod, descTpv, notas, pvp, iva, stockWeb, familiaId,
                        wcCategoryId, fabricanteNombre, online, publicar,
                        updatedAtStr, cfg, formato,
                        cantFormato](AccionImagenWoo accionImg, int mediaId,
                                     int wcBrandId, ModoActualizacionWoo modo) {
    const QString conn = (conf && !conf->getConexionLocal().isEmpty())
                             ? conf->getConexionLocal()
                             : QStringLiteral("DB");
    const QList<int> wcTagIds =
        GestorEtiquetasCatalogo::obtenerWcTagIdsArticulo(
            QSqlDatabase::database(conn), cod);
    return WooCommerceClient::construirPayloadProducto(
        cod, descTpv, notas, pvp, iva, stockWeb, familiaId, wcCategoryId,
        fabricanteNombre, online, publicar, updatedAtStr, accionImg, mediaId,
        cfg.preciosConIva, formato, cantFormato, wcBrandId, modo, wcTagIds);
  };

  auto finalizarProducto =
      [self, cod, silencioso, publicar, cfg, fabricanteNombre,
       regenerarFichaCompleta, construirBody, yaReintentoIdInvalido,
       esProductoInvalidoWoo, manejarIdInvalido](
          int wcIdExistente, AccionImagenWoo accionImg, int mediaIdEnviar,
          bool actualizarMediaBd, int mediaIdGuardar,
          const QString &hashGuardar, int mediaIdEliminarSiOk,
          const QString &avisoExtra) {
        if (!self || !self->m_wcClient)
          return;

        // Modo completo solo al crear un producto nuevo o cuando el usuario regenera la ficha
        const bool enviarFichaCompleta =
            (wcIdExistente <= 0 || regenerarFichaCompleta);
        const ModoActualizacionWoo modoEnvio =
            enviarFichaCompleta ? ModoActualizacionWoo::Completo
                                : ModoActualizacionWoo::Rutinario;

        auto ejecutarEnvioConMarca =
            [self, cod, wcIdExistente, silencioso, publicar, cfg, construirBody,
             accionImg, mediaIdEnviar, actualizarMediaBd, mediaIdGuardar,
             hashGuardar, mediaIdEliminarSiOk, avisoExtra, modoEnvio,
             yaReintentoIdInvalido, esProductoInvalidoWoo,
             manejarIdInvalido](int wcBrandId) {
              if (!self || !self->m_wcClient)
                return;
              const QJsonObject body =
                  construirBody(accionImg, mediaIdEnviar, wcBrandId, modoEnvio);
              auto alTerminar = [self, cod, wcIdExistente, silencioso, publicar,
                                 cfg, actualizarMediaBd, mediaIdGuardar,
                                 hashGuardar, mediaIdEliminarSiOk, avisoExtra,
                                 modoEnvio, yaReintentoIdInvalido,
                                 esProductoInvalidoWoo, manejarIdInvalido](
                                    const WooCommerceRespuesta &resp) {
          if (!self || !self->ui)
            return;
          const bool esArticuloVisible =
              (self->ui->lineEditCod->text().trimmed() == cod);
          if (!resp.ok) {
            // Limpiar cualquier imagen nueva que no llegó a enlazarse
            if (actualizarMediaBd && mediaIdGuardar > 0 &&
                cfg.tieneCredencialesWpMedia() && self->m_wcClient) {
              self->m_wcClient->eliminarImagenWp(
                  mediaIdGuardar, [cod](const WooCommerceRespuesta &) {
                    qDebug() << "Medio WP huérfano limpiado tras error en" << cod;
                  });
            }
            // Recuperación automática si el ID de producto guardado ya no existe en la web
            if (wcIdExistente > 0 && !*yaReintentoIdInvalido &&
                esProductoInvalidoWoo(resp)) {
              manejarIdInvalido(wcIdExistente);
              return;
            }
            if (!silencioso && self->ui->pushButtonPublicarWooCommerce) {
              self->ui->pushButtonPublicarWooCommerce->setEnabled(true);
            }
            qWarning() << "Error sincronizando artículo" << cod
                       << "con WooCommerce:" << resp.error;
            if (esArticuloVisible && self->ui->labelEstadoWcArticulo) {
              self->ui->labelEstadoWcArticulo->setText(
                  tr("⚠️ Error WooCommerce: %1").arg(resp.error));
            }
            if (!silencioso) {
              QMessageBox::warning(self, tr("Error WooCommerce"), resp.error);
            }
            return;
          }
          if (!silencioso && self->ui->pushButtonPublicarWooCommerce) {
            self->ui->pushButtonPublicarWooCommerce->setEnabled(true);
          }

          const int idFinal = resp.json.object().value("id").toInt();
          if (idFinal > 0) {
            const bool cambioId = (wcIdExistente != idFinal);
            if (esArticuloVisible) {
              self->m_wcProductIdActual = idFinal;
              if (actualizarMediaBd) {
                self->m_wcMediaIdActual =
                    (mediaIdGuardar > 0) ? mediaIdGuardar : 0;
                self->m_wcMediaHashActual = hashGuardar.trimmed();
              }
            }

            QSqlDatabase dbSave = QSqlDatabase::database(conf->getConexionLocal());
            baseDatos::actualizarEstadoMediaWoo(
                dbSave, cod, idFinal, actualizarMediaBd, mediaIdGuardar,
                hashGuardar);

            // Propagar a nubeCervantes si cambió el ID, la imagen o se recuperó de un ID obsoleto
            if (cambioId || actualizarMediaBd || *yaReintentoIdInvalido) {
              if (auto *sm = SyncManager::instance()) {
                sm->sincronizar();
              }
            }

            // Limpiar el medio anterior/borrado en WordPress solo tras confirmar éxito en WooCommerce
            if (mediaIdEliminarSiOk > 0 && cfg.tieneCredencialesWpMedia() &&
                self->m_wcClient) {
              self->m_wcClient->eliminarImagenWp(
                  mediaIdEliminarSiOk, [cod](const WooCommerceRespuesta &delResp) {
                    if (!delResp.ok) {
                      qWarning() << "No se pudo borrar el medio antiguo WP para"
                                 << cod << ":" << delResp.error;
                    }
                  });
            }

            if (esArticuloVisible && self->ui->labelEstadoWcArticulo) {
              QString txt =
                  publicar
                      ? tr("✅ Sincronizado en WooCommerce (ID #%1)").arg(idFinal)
                      : tr("✅ En borrador en WooCommerce (ID #%1)").arg(idFinal);
              if (modoEnvio == ModoActualizacionWoo::Rutinario) {
                txt += tr(" · Rutinario");
              }
              if (self->m_wcMediaIdActual > 0) {
                txt += tr(" · Foto #%1").arg(self->m_wcMediaIdActual);
              }
              if (!avisoExtra.isEmpty()) {
                txt += QStringLiteral(" · ") + avisoExtra;
              }
              self->ui->labelEstadoWcArticulo->setText(txt);
            }
          }

          if (!silencioso) {
            QString msg =
                wcIdExistente > 0
                    ? (modoEnvio == ModoActualizacionWoo::Rutinario
                           ? tr("Producto actualizado (modo rutinario: precio, stock, estado, GTIN y precio/unidad) en WooCommerce (ID #%1).").arg(idFinal)
                           : tr("Ficha completa actualizada correctamente en WooCommerce (ID #%1).").arg(idFinal))
                    : tr("Producto creado correctamente en WooCommerce (ID #%1).").arg(idFinal);
            if (!avisoExtra.isEmpty()) {
              msg += QStringLiteral("\n\n") + avisoExtra;
            }
            QMessageBox::information(self, tr("WooCommerce"), msg);
          }
        };

        if (wcIdExistente > 0) {
          self->m_wcClient->actualizarProducto(wcIdExistente, body, alTerminar);
        } else {
          self->m_wcClient->crearProducto(body, alTerminar);
        }
            };

        if (enviarFichaCompleta) {
          self->m_wcClient->resolverMarcaWoo(fabricanteNombre,
                                             ejecutarEnvioConMarca);
        } else {
          ejecutarEnvioConMarca(0);
        }
      };

  auto resolverImagenYEnviar =
      [self, cod, cfg, fotoBd, rutaFotoLocal, hashLocal, fotoBdSinArchivoLocal,
       wcMediaIdRef, wcMediaHashRef, silencioso, regenerarFichaCompleta,
       finalizarProducto](int wcIdExistente, int webImageId,
                          const QString &avisoBase = QString()) {
        if (!self)
          return;

        // En actualización rutinaria de producto ya existente, NO tocar la imagen destacada
        if (wcIdExistente > 0 && !regenerarFichaCompleta) {
          finalizarProducto(wcIdExistente, AccionImagenWoo::NoTocar, 0, false,
                            0, QString(), 0, avisoBase);
          return;
        }

        const int wcMediaIdActual = *wcMediaIdRef;
        const QString wcMediaHashActual = *wcMediaHashRef;

        // Capturar avisoBase por valor: combinarAviso se invoca también desde
        // el callback asíncrono de subirImagenWp una vez finalizada esta función.
        auto combinarAviso = [avisoBase](const QString &extra) -> QString {
          if (avisoBase.isEmpty())
            return extra;
          if (extra.isEmpty())
            return avisoBase;
          return avisoBase + QStringLiteral(" · ") + extra;
        };

        // Regla de seguridad: si la BD indica una foto que no existe en este equipo, no tocar la web
        if (fotoBdSinArchivoLocal) {
          const QString aviso = tr("Archivo de foto '%1' no encontrado localmente; imagen web conservada.")
                                    .arg(fotoBd);
          qWarning() << aviso << "(cod:" << cod << ")";
          finalizarProducto(wcIdExistente, AccionImagenWoo::NoTocar, 0, false,
                            0, QString(), 0, combinarAviso(aviso));
          return;
        }

        // Caso 4: Foto borrada en el TPV → quitar del producto y borrar el medio en WordPress
        if (fotoBd.isEmpty()) {
          if (wcIdExistente > 0 && (wcMediaIdActual > 0 || webImageId > 0)) {
            const int mediaBorrar =
                (wcMediaIdActual > 0) ? wcMediaIdActual : webImageId;
            QString aviso;
            if (!cfg.tieneCredencialesWpMedia()) {
              aviso = tr("Foto quitada del producto (sin credenciales WP para borrar el archivo de la biblioteca).");
            }
            finalizarProducto(wcIdExistente, AccionImagenWoo::BorrarImagen, 0,
                              true, 0, QString(), mediaBorrar,
                              combinarAviso(aviso));
          } else {
            const bool limpiarSucio =
                (wcMediaIdActual > 0 || !wcMediaHashActual.isEmpty());
            finalizarProducto(wcIdExistente, AccionImagenWoo::NoTocar, 0,
                              limpiarSucio, 0, QString(), 0, avisoBase);
          }
          return;
        }

        // Caso 1: Adopción inicial (los artículos ya publicados con foto en la web)
        if (wcMediaIdActual <= 0 && wcMediaHashActual.isEmpty() &&
            wcIdExistente > 0 && webImageId > 0) {
          finalizarProducto(wcIdExistente, AccionImagenWoo::NoTocar, 0, true,
                            webImageId, hashLocal, 0,
                            combinarAviso(tr("Foto web existente adoptada")));
          return;
        }

        // Caso 2: Foto sin cambios (mismo SHA-256)
        if (wcMediaIdActual > 0 && wcMediaHashActual == hashLocal) {
          if (wcIdExistente <= 0 || webImageId == 0) {
            finalizarProducto(wcIdExistente, AccionImagenWoo::AsignarMediaId,
                              wcMediaIdActual, false, 0, QString(), 0,
                              avisoBase);
          } else {
            finalizarProducto(wcIdExistente, AccionImagenWoo::NoTocar, 0, false,
                              0, QString(), 0, avisoBase);
          }
          return;
        }

        // Caso 3: Foto nueva o modificada (SHA-256 distinto aunque conserve el nombre)
        if (!cfg.tieneCredencialesWpMedia()) {
          finalizarProducto(
              wcIdExistente, AccionImagenWoo::NoTocar, 0, false, 0, QString(),
              0,
              combinarAviso(
                  tr("Sin credenciales de Medios WordPress; foto no subida.")));
          return;
        }

        // Validar resolución mínima para Google Merchant Center (aviso no bloqueante)
        QString avisoResolucion;
        const InfoResolucionImagen infoRes =
            WooCommerceClient::verificarResolucionImagen(rutaFotoLocal);
        if (infoRes.valida && !infoRes.cumpleMinimoGmc) {
          avisoResolucion = infoRes.aviso;
          qWarning() << "[WooCommerce]" << cod << ":" << avisoResolucion;
        }

        if (self->ui->labelEstadoWcArticulo) {
          self->ui->labelEstadoWcArticulo->setText(
              tr("⏳ Subiendo imagen a WordPress..."));
        }
        const QString ext = QFileInfo(rutaFotoLocal).suffix().toLower();
        const QString nombreDestino =
            ext.isEmpty() ? (cod + QStringLiteral(".jpg"))
                          : (cod + QLatin1Char('.') + ext);
        const int oldMediaId =
            (wcMediaIdActual > 0) ? wcMediaIdActual : qMax(0, webImageId);

        self->m_wcClient->subirImagenWp(
            rutaFotoLocal, nombreDestino,
            [self, cod, wcIdExistente, hashLocal, oldMediaId, avisoResolucion,
             finalizarProducto, combinarAviso](const WooCommerceRespuesta &upResp) {
              if (!self)
                return;
              if (!upResp.ok) {
                const QString aviso =
                    tr("Error subiendo foto: %1").arg(upResp.error);
                qWarning() << "Error subiendo imagen de" << cod
                           << "a WordPress:" << upResp.error;
                finalizarProducto(wcIdExistente, AccionImagenWoo::NoTocar, 0,
                                  false, 0, QString(), 0, combinarAviso(aviso));
                return;
              }
              const int nuevoMediaId = upResp.json.object().value("id").toInt();
              if (nuevoMediaId <= 0) {
                finalizarProducto(
                    wcIdExistente, AccionImagenWoo::NoTocar, 0, false, 0,
                    QString(), 0,
                    combinarAviso(tr(
                        "WordPress no devolvió un ID válido para la imagen.")));
                return;
              }
              const int eliminarLuego =
                  (oldMediaId > 0 && oldMediaId != nuevoMediaId) ? oldMediaId
                                                                 : 0;
              finalizarProducto(wcIdExistente, AccionImagenWoo::AsignarMediaId,
                                nuevoMediaId, true, nuevoMediaId, hashLocal,
                                eliminarLuego, combinarAviso(avisoResolucion));
            });
      };

  auto extraerWebImageId = [](const QJsonObject &prodObj) -> int {
    const QJsonArray imgs = prodObj.value(QStringLiteral("images")).toArray();
    if (imgs.isEmpty())
      return 0;
    return imgs.first().toObject().value(QStringLiteral("id")).toInt();
  };

  *buscarPorSkuYResolver = [self, cod, resolverImagenYEnviar, extraerWebImageId,
                            silencioso](const QString &avisoBase) {
    if (!self || !self->m_wcClient)
      return;
    // Evitar duplicados: comprobar antes por SKU si ya existe en la web
    self->m_wcClient->listarProductos(
        1, 1, QString(), cod,
        [self, cod, resolverImagenYEnviar, extraerWebImageId, silencioso,
         avisoBase](const WooCommerceRespuesta &resp) {
          if (!self)
            return;
          if (!resp.ok) {
            qWarning() << "Error buscando artículo por SKU" << cod
                       << "en WooCommerce:" << resp.error;
            if (!silencioso) {
              self->ui->pushButtonPublicarWooCommerce->setEnabled(true);
            }
            if (self->ui->labelEstadoWcArticulo) {
              self->ui->labelEstadoWcArticulo->setText(
                  tr("⚠️ Error WooCommerce: %1").arg(resp.error));
            }
            if (!silencioso) {
              QMessageBox::warning(self, tr("Error WooCommerce"), resp.error);
            }
            return;
          }
          int wcEncontrado = 0;
          int webImgId = 0;
          const QJsonArray arr = resp.json.array();
          if (!arr.isEmpty()) {
            const QJsonObject pObj = arr.first().toObject();
            wcEncontrado = pObj.value("id").toInt();
            webImgId = extraerWebImageId(pObj);
          }
          resolverImagenYEnviar(wcEncontrado, webImgId, avisoBase);
        });
  };

  if (wcIdActual > 0) {
    const bool necesitaConsultarWeb =
        regenerarFichaCompleta &&
        ((!hashLocal.isEmpty() && wcMediaIdActual <= 0 &&
          wcMediaHashActual.isEmpty()) ||
         (fotoBd.isEmpty() && wcMediaIdActual <= 0));
    if (necesitaConsultarWeb) {
      m_wcClient->obtenerProducto(
          wcIdActual,
          [self, cod, wcIdActual, resolverImagenYEnviar, extraerWebImageId,
           silencioso, yaReintentoIdInvalido, esProductoInvalidoWoo,
           manejarIdInvalido](const WooCommerceRespuesta &resp) {
            if (!self)
              return;
            if (!resp.ok) {
              // Recuperación automática si el ID de producto guardado ya no existe en la web
              if (!*yaReintentoIdInvalido && esProductoInvalidoWoo(resp)) {
                manejarIdInvalido(wcIdActual);
                return;
              }
              qWarning() << "Error consultando producto WC #" << wcIdActual
                         << "para" << cod << ":" << resp.error;
              if (!silencioso) {
                self->ui->pushButtonPublicarWooCommerce->setEnabled(true);
                QMessageBox::warning(self, tr("Error WooCommerce"), resp.error);
              }
              if (self->ui->labelEstadoWcArticulo) {
                self->ui->labelEstadoWcArticulo->setText(
                    tr("⚠️ Error WooCommerce: %1").arg(resp.error));
              }
              return;
            }
            const int webImgId = extraerWebImageId(resp.json.object());
            resolverImagenYEnviar(wcIdActual, webImgId);
          });
    } else {
      // No se consultó la web (-1 = desconocido): no reenviar 'images' para preservar la galería
      resolverImagenYEnviar(wcIdActual, -1);
    }
  } else {
    (*buscarPorSkuYResolver)(QString());
  }
}

// ─────────────────────────────────────────────────────────────────────────────
// Pestaña: Promociones y Packs
// ─────────────────────────────────────────────────────────────────────────────

/**
 * @brief Carga las promociones (como disparador o regalo) asociadas al artículo actual.
 */
void Articulos::cargarPromocionesArticulo() {
  ui->tableWidgetPromocionesArt->setRowCount(0);
  ui->tableWidgetPromocionesArt->verticalHeader()->setVisible(false);
  ui->tableWidgetPromocionesArt->horizontalHeader()->setSectionResizeMode(
      0, QHeaderView::Stretch);
  ui->tableWidgetPromocionesArt->horizontalHeader()->setSectionResizeMode(
      1, QHeaderView::ResizeToContents);
  ui->tableWidgetPromocionesArt->horizontalHeader()->setSectionResizeMode(
      2, QHeaderView::ResizeToContents);
  ui->tableWidgetPromocionesArt->horizontalHeader()->setSectionResizeMode(
      3, QHeaderView::Stretch);
  ui->tableWidgetPromocionesArt->horizontalHeader()->setSectionResizeMode(
      4, QHeaderView::ResizeToContents);
  ui->tableWidgetPromocionesArt->horizontalHeader()->setSectionResizeMode(
      5, QHeaderView::ResizeToContents);
  ui->tableWidgetPromocionesArt->horizontalHeader()->setSectionResizeMode(
      6, QHeaderView::ResizeToContents);

  const QString cod = ui->lineEditCod->text().trimmed();
  if (cod.isEmpty()) {
    return;
  }

  QSqlDatabase db = QSqlDatabase::database(conf->getConexionLocal());
  if (!db.isOpen()) {
    return;
  }

  QSqlQuery q(db);
  q.prepare(
      "SELECT p.uuid, p.nombre, p.tipo, pa.rol, p.activa, "
      "DATE_FORMAT(p.fecha_inicio, '%Y-%m-%d'), "
      "DATE_FORMAT(p.fecha_fin, '%Y-%m-%d'), "
      "p.todas_tiendas, p.cantidad_minima, p.cantidad_lleva, p.cantidad_paga, "
      "p.unidad_descuento, p.descuento_porcentaje, p.descuento_importe, "
      "p.precio_fijo, pa.cantidad, pa.descuento_regalo, pa.uuid "
      "FROM promocion_articulos pa "
      "INNER JOIN promociones p ON p.uuid = pa.promo_uuid "
      "WHERE pa.cod_articulo = ? "
      "ORDER BY p.activa DESC, p.prioridad ASC, p.nombre ASC");
  q.addBindValue(cod);
  if (!q.exec()) {
    return;
  }

  while (q.next()) {
    const QString promoUuid = q.value(0).toString();
    const QString nombre = q.value(1).toString();
    const QString tipo = q.value(2).toString();
    const QString rol = q.value(3).toString();
    const bool activa = q.value(4).toBool();
    const QString fIni = q.value(5).toString();
    const QString fFin = q.value(6).toString();
    const bool todasTiendas = q.value(7).toBool();
    const double cantMin = q.value(8).toDouble();
    const int lleva = q.value(9).toInt();
    const int paga = q.value(10).toInt();
    const int unidadDto = q.value(11).toInt();
    const double dtoPct = q.value(12).toDouble();
    const double dtoImp = q.value(13).toDouble();
    const double precioFijo = q.value(14).toDouble();
    const double cantArt = q.value(15).toDouble();
    const double dtoRegalo = q.value(16).toDouble();
    const QString relUuid = q.value(17).toString();

    const QString estado = DialogPromociones::estadoPromocion(activa, fIni, fFin);
    const QString vigencia =
        (fIni.isEmpty() && fFin.isEmpty())
            ? tr("Permanente")
            : QString("%1 → %2")
                  .arg(fIni.isEmpty() ? "..." : fIni,
                       fFin.isEmpty() ? "..." : fFin);
    const QString tiendasTxt = DialogPromociones::textoTiendasPromocion(
        promoUuid, todasTiendas, conf->getConexionLocal());

    QString detalle;
    if (rol == "REGALO") {
      detalle = tr("Regalo x%1 (-%2 %)")
                    .arg(QString::number(cantArt, 'g', 6),
                         QString::number(dtoRegalo, 'f', 2));
    } else {
      detalle = DialogPromociones::resumenRegla(
          tipo, cantMin, lleva, paga, unidadDto, dtoPct, dtoImp, precioFijo);
    }

    const int row = ui->tableWidgetPromocionesArt->rowCount();
    ui->tableWidgetPromocionesArt->insertRow(row);

    auto *itemNombre = new QTableWidgetItem(nombre);
    itemNombre->setData(Qt::UserRole, promoUuid);
    itemNombre->setData(Qt::UserRole + 1, relUuid);

    auto *itemRol =
        new QTableWidgetItem(rol == "REGALO" ? tr("Regalo") : tr("Disparador"));
    auto *itemEstado = new QTableWidgetItem(estado);
    if (estado == "Vigente") {
      itemEstado->setForeground(QColor("#2e7d32"));
    } else if (estado == "Programada") {
      itemEstado->setForeground(QColor("#1565c0"));
    } else if (estado == "Caducada") {
      itemEstado->setForeground(QColor("#c62828"));
    } else {
      itemEstado->setForeground(QColor("#616161"));
    }

    ui->tableWidgetPromocionesArt->setItem(row, 0, itemNombre);
    ui->tableWidgetPromocionesArt->setItem(
        row, 1,
        new QTableWidgetItem(DialogPromociones::nombreLegibleTipo(tipo)));
    ui->tableWidgetPromocionesArt->setItem(row, 2, itemRol);
    ui->tableWidgetPromocionesArt->setItem(row, 3, new QTableWidgetItem(detalle));
    ui->tableWidgetPromocionesArt->setItem(row, 4, new QTableWidgetItem(vigencia));
    ui->tableWidgetPromocionesArt->setItem(row, 5,
                                           new QTableWidgetItem(tiendasTxt));
    ui->tableWidgetPromocionesArt->setItem(row, 6, itemEstado);
  }
}

/**
 * @brief Carga el indicador es_pack y la lista de componentes del artículo actual.
 */
void Articulos::cargarComponentesPack() {
  ui->tableWidgetComponentesPack->setRowCount(0);
  ui->tableWidgetComponentesPack->verticalHeader()->setVisible(false);
  ui->tableWidgetComponentesPack->horizontalHeader()->setSectionResizeMode(
      0, QHeaderView::ResizeToContents);
  ui->tableWidgetComponentesPack->horizontalHeader()->setSectionResizeMode(
      1, QHeaderView::Stretch);
  for (int col = 2; col <= 6; ++col) {
    ui->tableWidgetComponentesPack->horizontalHeader()->setSectionResizeMode(
        col, QHeaderView::ResizeToContents);
  }

  const QString cod = ui->lineEditCod->text().trimmed();
  if (cod.isEmpty()) {
    QSignalBlocker blocker(ui->checkBoxEsPack);
    ui->checkBoxEsPack->setChecked(false);
    ui->widgetContenidoPack->setEnabled(false);
    ui->labelResumenPack->setText(tr("Sin componentes definidos."));
    return;
  }

  QSqlDatabase db = QSqlDatabase::database(conf->getConexionLocal());
  if (!db.isOpen()) {
    return;
  }

  bool esPack = false;
  QSqlQuery qFlag(db);
  qFlag.prepare("SELECT COALESCE(es_pack, 0) FROM articulos WHERE cod = ?");
  qFlag.addBindValue(cod);
  if (qFlag.exec() && qFlag.next()) {
    esPack = qFlag.value(0).toBool();
  }

  {
    QSignalBlocker blocker(ui->checkBoxEsPack);
    ui->checkBoxEsPack->setChecked(esPack);
  }
  ui->widgetContenidoPack->setEnabled(esPack);

  QSqlQuery q(db);
  q.prepare("SELECT pk.uuid, pk.cod_componente, "
            "COALESCE(a.descripcion, ''), pk.cantidad, "
            "COALESCE(a.pvp, 0), COALESCE(a.precio_compra, 0) "
            "FROM articulo_packs pk "
            "LEFT JOIN articulos a ON a.cod = pk.cod_componente "
            "WHERE pk.cod_pack = ? "
            "ORDER BY pk.orden ASC, pk.cod_componente ASC");
  q.addBindValue(cod);
  if (!q.exec()) {
    actualizarResumenPack();
    return;
  }

  while (q.next()) {
    const QString relUuid = q.value(0).toString();
    const QString codComp = q.value(1).toString();
    const QString descComp = q.value(2).toString();
    const double cant = q.value(3).toDouble();
    const double pvpUd = q.value(4).toDouble();
    const double costeUd = q.value(5).toDouble();
    const double subPvp = pvpUd * cant;
    const double subCoste = costeUd * cant;

    const int row = ui->tableWidgetComponentesPack->rowCount();
    ui->tableWidgetComponentesPack->insertRow(row);

    auto *itemCod = new QTableWidgetItem(codComp);
    itemCod->setData(Qt::UserRole, relUuid);
    auto *itemCant = new QTableWidgetItem(QString::number(cant, 'g', 6));
    itemCant->setData(Qt::UserRole, cant);
    auto *itemSubPvp =
        new QTableWidgetItem(QString::number(subPvp, 'f', 2) + " €");
    itemSubPvp->setData(Qt::UserRole, subPvp);
    auto *itemSubCoste =
        new QTableWidgetItem(QString::number(subCoste, 'f', 2) + " €");
    itemSubCoste->setData(Qt::UserRole, subCoste);

    ui->tableWidgetComponentesPack->setItem(row, 0, itemCod);
    ui->tableWidgetComponentesPack->setItem(row, 1,
                                            new QTableWidgetItem(descComp));
    ui->tableWidgetComponentesPack->setItem(row, 2, itemCant);
    ui->tableWidgetComponentesPack->setItem(
        row, 3, new QTableWidgetItem(QString::number(pvpUd, 'f', 2) + " €"));
    ui->tableWidgetComponentesPack->setItem(row, 4, itemSubPvp);
    ui->tableWidgetComponentesPack->setItem(
        row, 5, new QTableWidgetItem(QString::number(costeUd, 'f', 2) + " €"));
    ui->tableWidgetComponentesPack->setItem(row, 6, itemSubCoste);
  }

  actualizarResumenPack();
}

/**
 * @brief Actualiza el resumen de PVP combinado, ahorro y margen del pack actual.
 */
void Articulos::actualizarResumenPack() {
  const int filas = ui->tableWidgetComponentesPack->rowCount();
  if (filas == 0) {
    ui->labelResumenPack->setText(tr("Sin componentes definidos."));
    return;
  }

  double sumaPvp = 0.0;
  double sumaCoste = 0.0;
  for (int i = 0; i < filas; ++i) {
    sumaPvp += ui->tableWidgetComponentesPack->item(i, 4)
                   ->data(Qt::UserRole)
                   .toDouble();
    sumaCoste += ui->tableWidgetComponentesPack->item(i, 6)
                     ->data(Qt::UserRole)
                     .toDouble();
  }

  const double pvpPack = ui->lineEditPvp->text().replace(',', '.').toDouble();
  const double ahorro = sumaPvp - pvpPack;
  const double ahorroPct = sumaPvp > 0.0 ? (ahorro / sumaPvp) * 100.0 : 0.0;

  QString texto =
      tr("Suma PVP componentes: %1 €  |  PVP del Pack: %2 €  |  Ahorro: %3 € (%4 %)")
          .arg(QString::number(sumaPvp, 'f', 2),
               QString::number(pvpPack, 'f', 2),
               QString::number(ahorro, 'f', 2),
               QString::number(ahorroPct, 'f', 1));

  if (conf && conf->permisos() && conf->permisos()->tiene("articulos.coste")) {
    const double margen = pvpPack - sumaCoste;
    const double margenPct = pvpPack > 0.0 ? (margen / pvpPack) * 100.0 : 0.0;
    texto += tr("  |  Coste componentes: %1 €  |  Margen bruto: %2 € (%3 %)")
                 .arg(QString::number(sumaCoste, 'f', 2),
                      QString::number(margen, 'f', 2),
                      QString::number(margenPct, 'f', 1));
  }
  ui->labelResumenPack->setText(texto);
}

void Articulos::on_pushButtonNuevaPromoArt_clicked() {
  if (!conf || !conf->permisos() || !conf->permisos()->tiene("promociones")) {
    QMessageBox::warning(this, tr("Acceso restringido"),
                         tr("Solo el administrador puede gestionar las promociones."));
    return;
  }
  const QString cod = ui->lineEditCod->text().trimmed();
  if (cod.isEmpty()) {
    QMessageBox::warning(this, tr("Sin artículo"),
                         tr("Selecciona primero un artículo válido."));
    return;
  }
  DialogPromociones dlg(this);
  dlg.iniciarNuevaPromocionParaArticulo(cod);
  dlg.exec();
  cargarPromocionesArticulo();
  cargarEtiquetasArticulo();
}

void Articulos::on_pushButtonGestionarPromoArt_clicked() {
  if (!conf || !conf->permisos() || !conf->permisos()->tiene("promociones")) {
    QMessageBox::warning(this, tr("Acceso restringido"),
                         tr("Solo el administrador puede gestionar las promociones."));
    return;
  }
  DialogPromociones dlg(this);
  const int row = ui->tableWidgetPromocionesArt->currentRow();
  if (row >= 0) {
    const QString promoUuid = ui->tableWidgetPromocionesArt->item(row, 0)
                                  ->data(Qt::UserRole)
                                  .toString();
    dlg.seleccionarPromocion(promoUuid);
  }
  dlg.exec();
  cargarPromocionesArticulo();
  cargarEtiquetasArticulo();
}

void Articulos::on_tableWidgetPromocionesArt_cellDoubleClicked(int, int) {
  if (conf && conf->permisos() && conf->permisos()->tiene("promociones")) {
    on_pushButtonGestionarPromoArt_clicked();
  }
}

void Articulos::on_pushButtonQuitarPromoArt_clicked() {
  if (!conf || !conf->permisos() || !conf->permisos()->tiene("promociones")) {
    QMessageBox::warning(this, tr("Acceso restringido"),
                         tr("Solo el administrador puede gestionar las promociones."));
    return;
  }
  const int row = ui->tableWidgetPromocionesArt->currentRow();
  if (row < 0) {
    return;
  }
  const QString relUuid = ui->tableWidgetPromocionesArt->item(row, 0)
                              ->data(Qt::UserRole + 1)
                              .toString();
  const QString nombrePromo =
      ui->tableWidgetPromocionesArt->item(row, 0)->text();

  const auto resp = QMessageBox::question(
      this, tr("Quitar de promoción"),
      tr("¿Quitar este artículo de la promoción «%1»?").arg(nombrePromo),
      QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
  if (resp != QMessageBox::Yes) {
    return;
  }

  QSqlDatabase db = QSqlDatabase::database(conf->getConexionLocal());
  QSqlQuery q(db);
  q.prepare("DELETE FROM promocion_articulos WHERE uuid = ?");
  q.addBindValue(relUuid);
  if (!q.exec()) {
    QMessageBox::warning(this, tr("Error"),
                         tr("No se pudo quitar el artículo:\n%1")
                             .arg(q.lastError().text()));
    return;
  }
  cargarPromocionesArticulo();
  cargarEtiquetasArticulo();
}

void Articulos::on_checkBoxEsPack_toggled(bool checked) {
  const QString cod = ui->lineEditCod->text().trimmed();
  if (cod.isEmpty()) {
    QSignalBlocker blocker(ui->checkBoxEsPack);
    ui->checkBoxEsPack->setChecked(false);
    ui->widgetContenidoPack->setEnabled(false);
    return;
  }

  // Si se desmarca teniendo componentes definidos, confirmar antes
  if (!checked && ui->tableWidgetComponentesPack->rowCount() > 0) {
    const auto resp = QMessageBox::question(
        this, tr("Desmarcar Pack"),
        tr("Este artículo tiene %1 componente(s) definido(s).\n"
           "¿Deseas desmarcarlo como Pack? (Los componentes se conservarán "
           "por si vuelves a activarlo).")
            .arg(ui->tableWidgetComponentesPack->rowCount()),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
    if (resp != QMessageBox::Yes) {
      QSignalBlocker blocker(ui->checkBoxEsPack);
      ui->checkBoxEsPack->setChecked(true);
      return;
    }
  }

  QSqlDatabase db = QSqlDatabase::database(conf->getConexionLocal());
  QSqlQuery q(db);
  q.prepare("UPDATE articulos SET es_pack = ? WHERE cod = ?");
  q.addBindValue(checked ? 1 : 0);
  q.addBindValue(cod);
  if (!q.exec()) {
    QMessageBox::warning(this, tr("Error"),
                         tr("No se pudo actualizar el estado de Pack:\n%1")
                             .arg(q.lastError().text()));
    QSignalBlocker blocker(ui->checkBoxEsPack);
    ui->checkBoxEsPack->setChecked(!checked);
    return;
  }
  ui->widgetContenidoPack->setEnabled(checked);
}

void Articulos::on_pushButtonAnadirCompPack_clicked() {
  const QString codPack = ui->lineEditCod->text().trimmed();
  if (codPack.isEmpty()) {
    return;
  }

  QSqlDatabase db = QSqlDatabase::database(conf->getConexionLocal());
  QSqlQuery consulta = base.buscarProducto(db, "articulos", "");
  BuscarProducto dlg(this, consulta);
  if (dlg.exec() != QDialog::Accepted || dlg.resultado.trimmed().isEmpty()) {
    return;
  }

  const QString codComp = dlg.resultado.trimmed();
  if (codComp == codPack) {
    QMessageBox::warning(this, tr("Componente no válido"),
                         tr("Un pack no puede contenerse a sí mismo."));
    return;
  }

  bool ok = false;
  const double cant = QInputDialog::getDouble(
      this, tr("Cantidad del componente"),
      tr("Unidades de %1 dentro del pack:").arg(codComp), 1.0, 0.001, 9999.0, 3,
      &ok);
  if (!ok) {
    return;
  }

  const int orden = ui->tableWidgetComponentesPack->rowCount() + 1;
  QSqlQuery q(db);
  q.prepare("INSERT INTO articulo_packs "
            "(uuid, cod_pack, cod_componente, cantidad, orden) "
            "VALUES (?, ?, ?, ?, ?) "
            "ON DUPLICATE KEY UPDATE cantidad = VALUES(cantidad)");
  q.addBindValue(QUuid::createUuid().toString(QUuid::WithoutBraces));
  q.addBindValue(codPack);
  q.addBindValue(codComp);
  q.addBindValue(cant);
  q.addBindValue(orden);
  if (!q.exec()) {
    QMessageBox::warning(this, tr("Error"),
                         tr("No se pudo añadir el componente al pack:\n%1")
                             .arg(q.lastError().text()));
    return;
  }
  cargarComponentesPack();
}


void Articulos::on_pushButtonEditarCantPack_clicked() {
  const int row = ui->tableWidgetComponentesPack->currentRow();
  if (row < 0) {
    return;
  }
  const QString relUuid = ui->tableWidgetComponentesPack->item(row, 0)
                              ->data(Qt::UserRole)
                              .toString();
  const QString desc = ui->tableWidgetComponentesPack->item(row, 1)->text();
  const double cantActual = ui->tableWidgetComponentesPack->item(row, 2)
                                ->data(Qt::UserRole)
                                .toDouble();

  bool ok = false;
  const double cant = QInputDialog::getDouble(
      this, tr("Cambiar cantidad"),
      tr("Cantidad para %1:").arg(desc), cantActual, 0.001, 9999.0, 3, &ok);
  if (!ok) {
    return;
  }

  QSqlDatabase db = QSqlDatabase::database(conf->getConexionLocal());
  QSqlQuery q(db);
  q.prepare("UPDATE articulo_packs SET cantidad = ? WHERE uuid = ?");
  q.addBindValue(cant);
  q.addBindValue(relUuid);
  if (!q.exec()) {
    QMessageBox::warning(this, tr("Error"),
                         tr("No se pudo actualizar la cantidad:\n%1")
                             .arg(q.lastError().text()));
    return;
  }
  cargarComponentesPack();
}


void Articulos::on_pushButtonQuitarCompPack_clicked() {
  const int row = ui->tableWidgetComponentesPack->currentRow();
  if (row < 0) {
    return;
  }
  const QString relUuid = ui->tableWidgetComponentesPack->item(row, 0)
                              ->data(Qt::UserRole)
                              .toString();
  const QString desc = ui->tableWidgetComponentesPack->item(row, 1)->text();

  const auto resp = QMessageBox::question(
      this, tr("Quitar componente"),
      tr("¿Quitar «%1» de este pack?").arg(desc),
      QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
  if (resp != QMessageBox::Yes) {
    return;
  }

  QSqlDatabase db = QSqlDatabase::database(conf->getConexionLocal());
  QSqlQuery q(db);
  q.prepare("DELETE FROM articulo_packs WHERE uuid = ?");
  q.addBindValue(relUuid);
  if (!q.exec()) {
    QMessageBox::warning(this, tr("Error"),
                         tr("No se pudo quitar el componente:\n%1")
                             .arg(q.lastError().text()));
    return;
  }
  cargarComponentesPack();
}

// ── Gestión de etiquetas de catálogo en la ficha del artículo ──

void Articulos::cargarEtiquetasCatalogoCombo() {
  if (!ui->comboBoxEtiquetaArt)
    return;

  const QString conn = (conf && !conf->getConexionLocal().isEmpty())
                           ? conf->getConexionLocal()
                           : QStringLiteral("DB");
  QSqlDatabase db = QSqlDatabase::database(conn);
  const QList<EtiquetaCatalogo> todas =
      GestorEtiquetasCatalogo::listarEtiquetas(db);

  ui->comboBoxEtiquetaArt->clear();
  for (const EtiquetaCatalogo &et : todas) {
    ui->comboBoxEtiquetaArt->addItem(
        QStringLiteral("%1 (%2)").arg(et.nombre, et.grupo), et.uuid);
  }
  ui->comboBoxEtiquetaArt->setCurrentIndex(-1);
}

void Articulos::cargarEtiquetasArticulo() {
  if (!ui->listWidgetEtiquetasArt)
    return;

  cargarEtiquetasCatalogoCombo();
  ui->listWidgetEtiquetasArt->clear();

  const QString cod = ui->lineEditCod->text().trimmed();
  if (cod.isEmpty())
    return;

  const QString conn = (conf && !conf->getConexionLocal().isEmpty())
                           ? conf->getConexionLocal()
                           : QStringLiteral("DB");
  QSqlDatabase db = QSqlDatabase::database(conn);
  const QList<EtiquetaCatalogo> asignadas =
      GestorEtiquetasCatalogo::listarEtiquetasArticulo(db, cod);

  int webCount = 0;
  for (const EtiquetaCatalogo &et : asignadas) {
    if (et.visibleWeb)
      ++webCount;
    const QString sufijo = et.visibleWeb ? tr("Web") : tr("Interna");
    auto *item = new QListWidgetItem(
        QStringLiteral("%1  [%2 · %3]").arg(et.nombre, et.grupo, sufijo),
        ui->listWidgetEtiquetasArt);
    item->setData(Qt::UserRole, et.uuid);
    QPixmap px(12, 12);
    px.fill(QColor(et.colorHex.isEmpty() ? QStringLiteral("#1976d2")
                                         : et.colorHex));
    item->setIcon(QIcon(px));
  }

  ui->labelResumenEtiquetasArt->setText(
      tr("%1 etiqueta(s) asignada(s) (%2 visible(s) en WooCommerce).")
          .arg(asignadas.size())
          .arg(webCount));
}

void Articulos::on_pushButtonAgregarEtiquetaArt_clicked() {
  const QString cod = ui->lineEditCod->text().trimmed();
  if (cod.isEmpty()) {
    QMessageBox::warning(this, tr("Sin artículo"),
                         tr("Guarda o selecciona un artículo antes de asignar etiquetas."));
    return;
  }

  const QString conn = (conf && !conf->getConexionLocal().isEmpty())
                           ? conf->getConexionLocal()
                           : QStringLiteral("DB");
  QSqlDatabase db = QSqlDatabase::database(conn);
  const int idTienda = conf ? conf->getIdTienda() : 0;

  QString uuidAsignar;
  const int idxCombo = ui->comboBoxEtiquetaArt->currentIndex();
  const QString textoEdit = ui->comboBoxEtiquetaArt->currentText().trimmed();

  // Si el usuario eligió una entrada exacta de la lista desplegable
  if (idxCombo >= 0 &&
      textoEdit == ui->comboBoxEtiquetaArt->itemText(idxCombo)) {
    uuidAsignar = ui->comboBoxEtiquetaArt->itemData(idxCombo).toString();
  } else if (!textoEdit.isEmpty()) {
    // Texto libre: pasar por el sistema anti-duplicados (exacta -> alias -> similitud)
    const CoincidenciaEtiqueta coinc =
        GestorEtiquetasCatalogo::buscarCoincidencia(db, textoEdit, QString(),
                                                    0.78);
    if (coinc.tipo == TipoCoincidenciaEtiqueta::Exacta ||
        coinc.tipo == TipoCoincidenciaEtiqueta::Alias) {
      uuidAsignar = coinc.etiqueta.uuid;
    } else if (coinc.tipo == TipoCoincidenciaEtiqueta::SimilarLexica) {
      QMessageBox box(this);
      box.setIcon(QMessageBox::Question);
      box.setWindowTitle(tr("Etiqueta similar detectada"));
      box.setText(
          tr("Ya existe una etiqueta similar: <b>%1</b> (%2%).\n¿Quieres usar la existente o crear '%3' como etiqueta nueva?")
              .arg(coinc.etiqueta.nombre)
              .arg(qRound(coinc.similitud * 100.0))
              .arg(textoEdit));
      QPushButton *btnUsar =
          box.addButton(tr("Usar existente"), QMessageBox::AcceptRole);
      QPushButton *btnCrear =
          box.addButton(tr("Crear nueva"), QMessageBox::ActionRole);
      box.addButton(QMessageBox::Cancel);
      box.exec();
      if (box.clickedButton() == btnUsar) {
        uuidAsignar = coinc.etiqueta.uuid;
      } else if (box.clickedButton() == btnCrear) {
        QString err;
        if (!GestorEtiquetasCatalogo::crearEtiqueta(
                db, textoEdit, QStringLiteral("General"),
                QStringLiteral("#1976d2"), true, idTienda, &uuidAsignar,
                &err)) {
          QMessageBox::warning(this, tr("Error al crear etiqueta"), err);
          return;
        }
      } else {
        return;
      }
    } else {
      if (QMessageBox::question(
              this, tr("Crear nueva etiqueta"),
              tr("La etiqueta <b>%1</b> no existe todavía.\n¿Deseas crearla (visible en web) y asignarla a este artículo?")
                  .arg(textoEdit)) != QMessageBox::Yes) {
        return;
      }
      QString err;
      if (!GestorEtiquetasCatalogo::crearEtiqueta(
              db, textoEdit, QStringLiteral("General"),
              QStringLiteral("#1976d2"), true, idTienda, &uuidAsignar, &err)) {
        QMessageBox::warning(this, tr("Error al crear etiqueta"), err);
        return;
      }
    }
  }

  if (uuidAsignar.isEmpty())
    return;

  QString err;
  if (!GestorEtiquetasCatalogo::asignarEtiquetaArticulo(db, cod, uuidAsignar,
                                                        idTienda, &err)) {
    QMessageBox::warning(this, tr("Error al asignar etiqueta"), err);
    return;
  }

  cargarEtiquetasArticulo();
  sincronizarTagsArticuloConWoo(cod);
}

void Articulos::on_pushButtonQuitarEtiquetaArt_clicked() {
  const QString cod = ui->lineEditCod->text().trimmed();
  const auto items = ui->listWidgetEtiquetasArt->selectedItems();
  if (cod.isEmpty() || items.isEmpty())
    return;

  const QString uuid = items.first()->data(Qt::UserRole).toString();
  const QString conn = (conf && !conf->getConexionLocal().isEmpty())
                           ? conf->getConexionLocal()
                           : QStringLiteral("DB");
  QSqlDatabase db = QSqlDatabase::database(conn);
  const int idTienda = conf ? conf->getIdTienda() : 0;

  QString err;
  if (!GestorEtiquetasCatalogo::quitarEtiquetaArticulo(db, cod, uuid, idTienda,
                                                       &err)) {
    QMessageBox::warning(this, tr("Error al quitar etiqueta"), err);
    return;
  }

  cargarEtiquetasArticulo();
  sincronizarTagsArticuloConWoo(cod);
}

void Articulos::sincronizarTagsArticuloConWoo(const QString &cod) {
  if (cod.trimmed().isEmpty() || m_wcProductIdActual <= 0 || !m_wcClient)
    return;

  const WooCommerceConfig cfg = WooCommerceClient::cargarConfiguracion();
  if (!cfg.habilitado || !cfg.tieneCredenciales())
    return;
  m_wcClient->setConfiguracion(cfg);

  const QString conn = (conf && !conf->getConexionLocal().isEmpty())
                           ? conf->getConexionLocal()
                           : QStringLiteral("DB");
  QSqlDatabase db = QSqlDatabase::database(conn);
  const QList<EtiquetaCatalogo> asignadas =
      GestorEtiquetasCatalogo::listarEtiquetasArticulo(db, cod);

  // Detectar etiquetas visibles en web que aún no tienen wc_tag_id
  QList<EtiquetaCatalogo> pendientesCrear;
  for (const EtiquetaCatalogo &et : asignadas) {
    if (et.visibleWeb && et.wcTagId <= 0) {
      pendientesCrear.append(et);
    }
  }

  const int wcProductId = m_wcProductIdActual;
  QPointer<Articulos> self(this);

  auto enviarTagsProducto = [self, cod, wcProductId, conn]() {
    if (!self || !self->m_wcClient)
      return;
    const QList<int> wcTagIds =
        GestorEtiquetasCatalogo::obtenerWcTagIdsArticulo(
            QSqlDatabase::database(conn), cod);
    QJsonArray tagsArr;
    for (int id : wcTagIds) {
      if (id > 0) {
        QJsonObject t;
        t[QStringLiteral("id")] = id;
        tagsArr.append(t);
      }
    }
    QJsonObject body;
    body[QStringLiteral("tags")] = tagsArr;
    self->m_wcClient->actualizarProducto(
        wcProductId, body, [self, cod](const WooCommerceRespuesta &resp) {
          if (!self)
            return;
          if (!resp.ok) {
            qWarning() << "No se pudieron actualizar las etiquetas en WooCommerce para"
                       << cod << ":" << resp.error;
            if (self->ui->labelResumenEtiquetasArt) {
              self->ui->labelResumenEtiquetasArt->setText(
                  tr("Guardado en local; error al actualizar en web: %1")
                      .arg(resp.error));
            }
          } else if (self->ui->labelResumenEtiquetasArt) {
            self->ui->labelResumenEtiquetasArt->setText(
                tr("Etiquetas sincronizadas con WooCommerce."));
          }
        });
  };

  if (pendientesCrear.isEmpty()) {
    enviarTagsProducto();
    return;
  }

  // Crear primero en WooCommerce las etiquetas web sin wc_tag_id y luego asignarlas
  auto restantes = std::make_shared<int>(pendientesCrear.size());
  for (const EtiquetaCatalogo &et : pendientesCrear) {
    const QString etUuid = et.uuid;
    m_wcClient->crearTag(
        et.nombre, et.slug,
        [self, conn, etUuid, restantes,
         enviarTagsProducto](const WooCommerceRespuesta &resp) {
          if (!self)
            return;
          if (resp.ok) {
            const int nuevoId =
                resp.json.object().value(QStringLiteral("id")).toInt();
            if (nuevoId > 0) {
              GestorEtiquetasCatalogo::actualizarWcTagId(
                  QSqlDatabase::database(conn), etUuid, nuevoId);
            }
          }
          --(*restantes);
          if (*restantes == 0) {
            enviarTagsProducto();
          }
        });
  }
}

void Articulos::on_pushButtonGestionarEtiquetasArt_clicked() {
  DialogEtiquetasCatalogo dlg(this);
  dlg.exec();
  cargarEtiquetasArticulo();
}

#include "notaswidget.h"
#include "configuracion.h"
#include "gestorencargosdialog.h"
#include "dialognueva_nota.h"
#include <QAbstractItemDelegate>
#include <QApplication>
#include <QCheckBox>
#include <QPainter>
#include <QRegularExpression>
#include <QStyledItemDelegate>

extern Configuracion *conf;

// ─────────────────────────────────────────────────────────────
// Delegate para colorear filas según prioridad y estado
// ─────────────────────────────────────────────────────────────
class NotasColorDelegate : public QStyledItemDelegate {
public:
  explicit NotasColorDelegate(QObject *parent = nullptr)
      : QStyledItemDelegate(parent) {}

  void paint(QPainter *painter, const QStyleOptionViewItem &option,
             const QModelIndex &index) const override {
    QStyleOptionViewItem opt = option;
    initStyleOption(&opt, index);

    // Columna de prioridad = 1, estado = 6 (en el modelo fuente)
    // Obtenemos fila del modelo fuente a través del proxy
    const QAbstractItemModel *m = index.model();
    QString prioridad = m->data(m->index(index.row(), 1)).toString();
    QString estado = m->data(m->index(index.row(), 6)).toString();

    QColor bg;
    QColor text = QColor(33, 33, 33);
    if (estado == "Completada") {
      bg = QColor(232, 245, 233); // Verde muy suave (Material Green 50)
      text = QColor(56, 142, 60); // Verde oscuro para texto
    } else if (prioridad == "Alta") {
      bg = QColor(255, 235, 238); // Rojo muy suave (Material Red 50)
      text = QColor(198, 40, 40); // Rojo oscuro para texto
    } else if (prioridad == "Normal") {
      bg = QColor(241, 248, 233); // Verde muy claro (App Theme Light)
      text = QColor(85, 139, 47); // Verde oscuro de la aplicación
    } else {
      bg = QColor(250, 250, 250);   // Gris muy suave
      text = QColor(117, 117, 117); // Gris para texto
    }

    if (opt.state & QStyle::State_Selected) {
      bg = bg.darker(108);
    }

    painter->fillRect(opt.rect, bg);
    painter->setPen(text);

    // Dibujamos el texto manualmente para controlar el color dinámico si no
    // está seleccionado
    if (!(opt.state & QStyle::State_Selected)) {
      opt.palette.setColor(QPalette::Text, text);
      opt.palette.setColor(QPalette::WindowText, text);
    }

    opt.backgroundBrush = Qt::NoBrush;
    QApplication::style()->drawControl(QStyle::CE_ItemViewItem, &opt, painter);

    // Línea divisoria sutil en la parte inferior de la fila
    painter->setPen(QColor(0, 0, 0, 20));
    painter->drawLine(opt.rect.bottomLeft(), opt.rect.bottomRight());
  }
};

// ─────────────────────────────────────────────────────────────
// Proxy para búsqueda multi-palabra insensible a mayúsculas y tildes
// ─────────────────────────────────────────────────────────────
class NotasFilterProxyModel : public QSortFilterProxyModel {
public:
  explicit NotasFilterProxyModel(QObject *parent = nullptr)
      : QSortFilterProxyModel(parent) {}

  void setTextoFiltro(const QString &texto) {
    const QString normalizado = normalizarTexto(texto);
    QStringList nuevasPalabras;
    if (!normalizado.isEmpty()) {
      nuevasPalabras = normalizado.split(QRegularExpression("\\s+"),
                                         Qt::SkipEmptyParts);
    }
    if (nuevasPalabras == m_palabras) {
      return;
    }
    beginFilterChange();
    m_palabras = nuevasPalabras;
    endFilterChange(QSortFilterProxyModel::Direction::Rows);
  }

protected:
  bool filterAcceptsRow(int sourceRow,
                        const QModelIndex &sourceParent) const override {
    if (m_palabras.isEmpty()) {
      return true;
    }
    const QAbstractItemModel *m = sourceModel();
    if (!m) {
      return true;
    }

    // Combinar prioridad(1), título(2), usuario(3), creada(4), límite(5) y
    // descripción(7) para buscar aunque la columna descripción esté oculta.
    static const int colsBusqueda[] = {1, 2, 3, 4, 5, 7};
    QString combinado;
    for (int col : colsBusqueda) {
      combinado += m->data(m->index(sourceRow, col, sourceParent)).toString();
      combinado += QLatin1Char(' ');
    }
    const QString textoFila = normalizarTexto(combinado);

    for (const QString &palabra : m_palabras) {
      if (!textoFila.contains(palabra)) {
        return false;
      }
    }
    return true;
  }

private:
  static QString normalizarTexto(const QString &s) {
    const QString descompuesta =
        s.trimmed().toLower().normalized(QString::NormalizationForm_D);
    QString resultado;
    resultado.reserve(descompuesta.size());
    for (const QChar &ch : descompuesta) {
      if (ch.category() != QChar::Mark_NonSpacing) {
        resultado.append(ch);
      }
    }
    return resultado;
  }

  QStringList m_palabras;
};

// ─────────────────────────────────────────────────────────────
// NotasWidget
// ─────────────────────────────────────────────────────────────
NotasWidget::NotasWidget(QWidget *parent)
    : QWidget(parent), tablaView(nullptr), modelo(nullptr), proxyModel(nullptr),
      btnNueva(nullptr), btnEncargos(nullptr), cboFiltro(nullptr),
      txtBuscar(nullptr), lblCoincidencias(nullptr), lblContador(nullptr),
      delegate(new NotasColorDelegate(this)) {
  conexionDB = conf->getConexionLocal();
  setupUi();
  refrescar();
}

void NotasWidget::setConexion(const QString &conn) {
  conexionDB = conn;
  refrescar();
}

void NotasWidget::setupUi() {
  // ── Barra superior ──────────────────────────────────────
  btnNueva = new QPushButton(tr("➕ Nueva nota"), this);
  btnNueva->setObjectName("btnNuevaNota");
  btnNueva->setMinimumHeight(40);

  btnEncargos = new QPushButton(tr("📦 Encargos"), this);
  btnEncargos->setObjectName("btnEncargos");
  btnEncargos->setMinimumHeight(40);
  connect(btnEncargos, &QPushButton::clicked, this, [this]() {
    GestorEncargosDialog dial("", this);
    dial.exec();
  });

  cboFiltro = new QComboBox(this);
  cboFiltro->addItems({tr("Todas"), tr("Pendientes"), tr("Completadas")});
  cboFiltro->setFixedWidth(120);
  cboFiltro->setCurrentText("Pendientes");

  lblContador = new QLabel(this);
  lblContador->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
  lblContador->setStyleSheet("color: #C62828; font-weight: bold;");

  QHBoxLayout *topBar = new QHBoxLayout;
  topBar->addWidget(btnNueva);
  topBar->addWidget(btnEncargos);
  topBar->addSpacing(10);
  topBar->addWidget(new QLabel(tr("Filtrar:"), this));
  topBar->addWidget(cboFiltro);
  topBar->addStretch();
  topBar->addWidget(lblContador);

  // ── Barra de búsqueda ───────────────────────────────────
  txtBuscar = new QLineEdit(this);
  txtBuscar->setObjectName("txtBuscarNotas");
  txtBuscar->setPlaceholderText(
      tr("🔍 Buscar notas por título, descripción o usuario..."));
  txtBuscar->setClearButtonEnabled(true);
  txtBuscar->setMinimumHeight(30);

  lblCoincidencias = new QLabel(this);
  lblCoincidencias->setStyleSheet("color: #616161; font-size: 9pt;");
  lblCoincidencias->setVisible(false);

  QHBoxLayout *searchBar = new QHBoxLayout;
  searchBar->addWidget(txtBuscar);
  searchBar->addWidget(lblCoincidencias);

  // ── Tabla ───────────────────────────────────────────────
  modelo = new QSqlQueryModel(this);
  proxyModel = new NotasFilterProxyModel(this);
  proxyModel->setSourceModel(modelo);

  tablaView = new QTableView(this);
  tablaView->setModel(proxyModel);
  tablaView->setItemDelegate(delegate);
  tablaView->setSelectionBehavior(QAbstractItemView::SelectRows);
  tablaView->setSelectionMode(QAbstractItemView::SingleSelection);
  tablaView->setEditTriggers(QAbstractItemView::NoEditTriggers);
  tablaView->setContextMenuPolicy(Qt::CustomContextMenu);
  tablaView->verticalHeader()->setDefaultSectionSize(32);

  // Permitir la ordenación de la tabla al hacer clic en las cabeceras de columna
  tablaView->setSortingEnabled(true);

  // Dejamos que el estilo global style.qss maneje la tabla
  // Solo ajustamos que no muestre la rejilla para un look más moderno
  tablaView->setShowGrid(false);

  tablaView->horizontalHeader()->setStretchLastSection(false);
  tablaView->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
  tablaView->setAlternatingRowColors(false);
  tablaView->setColumnHidden(0, true); // id
  tablaView->setColumnHidden(7, true); // descripcion
  tablaView->setToolTip(
      tr("Doble clic para ver/editar. Clic derecho para más opciones."));

  // ── Layout principal ─────────────────────────────────────
  QVBoxLayout *mainLayout = new QVBoxLayout(this);
  mainLayout->setContentsMargins(6, 6, 6, 6);
  mainLayout->setSpacing(4);

  // Título de sección con estilo premium ajustado al tema
  QLabel *titulo = new QLabel(tr("📋  NOTAS"), this);
  titulo->setStyleSheet("font-size: 11pt; font-weight: bold; color: #558b2f; "
                        "letter-spacing: 1px;");

  QPushButton *btnOcultar = new QPushButton("✖", this);
  btnOcultar->setToolTip(tr("Ocultar panel de notas"));
  btnOcultar->setFixedSize(24, 24);
  btnOcultar->setStyleSheet("QPushButton { border: none; background: "
                            "transparent; color: #9E9E9E; font-weight: bold; }"
                            "QPushButton:hover { color: #ef5350; }");

  QHBoxLayout *headerTitle = new QHBoxLayout;
  headerTitle->addWidget(titulo);
  headerTitle->addStretch();
  headerTitle->addWidget(btnOcultar);

  QFrame *linea = new QFrame(this);
  linea->setFrameShape(QFrame::HLine);
  linea->setFrameShadow(QFrame::Plain);
  linea->setStyleSheet("color: #dcedc8;"); // color de borde suave del tema

  mainLayout->addLayout(headerTitle);
  mainLayout->addWidget(linea);
  mainLayout->addLayout(topBar);
  mainLayout->addLayout(searchBar);
  mainLayout->addWidget(tablaView);

  this->setObjectName("NotasWidget");
  this->setStyleSheet("QWidget#NotasWidget { background-color: #ffffff; "
                      "border: 1px solid #e0e0e0; border-radius: 8px; }");
  setLayout(mainLayout);

  // ── Conexiones ───────────────────────────────────────────
  connect(btnNueva, &QPushButton::clicked, this, &NotasWidget::onNuevaNota);
  connect(btnOcultar, &QPushButton::clicked, this, &NotasWidget::hideRequested);
  connect(cboFiltro, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
          &NotasWidget::onFiltroChanged);
  connect(txtBuscar, &QLineEdit::textChanged, this,
          &NotasWidget::onBuscarTextChanged);
  connect(tablaView, &QTableView::customContextMenuRequested, this,
          &NotasWidget::onContextMenu);
  connect(tablaView, &QTableView::doubleClicked, this,
          &NotasWidget::onDoubleClicked);

  aplicarPermisos();
}

/**
 * @brief Aplica las restricciones de permisos sobre los controles de la interfaz de notas.
 *
 * Evalúa las claves "notas.crear" y "encargos" del GestorPermisos para activar o
 * desactivar los botones de acción ("➕ Nueva nota" y "📦 Encargos").
 */
void NotasWidget::aplicarPermisos() {
  if (!conf || !conf->permisos())
    return;

  if (btnNueva)
    btnNueva->setEnabled(conf->permisos()->tiene("notas.crear"));

  if (btnEncargos)
    btnEncargos->setEnabled(conf->permisos()->tiene("encargos"));
}

// ─────────────────────────────────────────────────────────────
// Refrescar datos
// ─────────────────────────────────────────────────────────────
void NotasWidget::refrescar() {
  QString filtro;
  if (cboFiltro) {
    int idx = cboFiltro->currentIndex();
    if (idx == 1)
      filtro = "Pendiente";
    else if (idx == 2)
      filtro = "Completada";
  }

  QSqlQueryModel *nuevoModelo = base.consultarNotas(conexionDB, filtro);
  proxyModel->setSourceModel(nuevoModelo);
  if (modelo) {
    modelo->deleteLater();
  }
  modelo = nuevoModelo;

  // Ajustar anchos de columna
  tablaView->setColumnHidden(0, true);                  // id
  tablaView->setColumnHidden(7, true);                  // descripcion
  tablaView->horizontalHeader()->resizeSection(1, 75);  // Prioridad
  tablaView->horizontalHeader()->resizeSection(2, 200); // Título
  tablaView->horizontalHeader()->resizeSection(3, 100); // Usuario
  tablaView->horizontalHeader()->resizeSection(4, 120); // Creada
  tablaView->horizontalHeader()->resizeSection(5, 90);  // Límite
  tablaView->horizontalHeader()->resizeSection(6, 90);  // Estado

  actualizarContador();
  actualizarCoincidencias();
}

void NotasWidget::onBuscarTextChanged(const QString &texto) {
  if (proxyModel) {
    proxyModel->setTextoFiltro(texto);
  }
  actualizarCoincidencias();
}

void NotasWidget::actualizarCoincidencias() {
  if (!lblCoincidencias || !txtBuscar || !proxyModel) {
    return;
  }
  const bool hayTexto = !txtBuscar->text().trimmed().isEmpty();
  if (!hayTexto) {
    lblCoincidencias->setVisible(false);
    return;
  }
  lblCoincidencias->setText(
      QString(tr("%1 resultado(s)")).arg(proxyModel->rowCount()));
  lblCoincidencias->setVisible(true);
}

void NotasWidget::actualizarContador() {
  int pendientes = base.contarNotasPendientes(conexionDB);
  emit pendingCountChanged(pendientes);

  if (pendientes > 0)
    lblContador->setText(QString(tr("⚠ %1 pendiente(s)")).arg(pendientes));
  else
    lblContador->setText(tr("✓ Sin pendientes"));
  lblContador->setStyleSheet(pendientes > 0
                                 ? "color: #C62828; font-weight: bold;"
                                 : "color: #2E7D32; font-weight: bold;");
}

// ─────────────────────────────────────────────────────────────
// Obtener ID de la nota seleccionada
// ─────────────────────────────────────────────────────────────
int NotasWidget::idNotaSeleccionada() {
  QModelIndex idx = tablaView->currentIndex();
  if (!idx.isValid())
    return -1;
  // Columna 0 = id (hidden pero presente en el modelo)
  QModelIndex idxSource = proxyModel->mapToSource(idx);
  return modelo->data(modelo->index(idxSource.row(), 0)).toInt();
}

// ─────────────────────────────────────────────────────────────
// Diálogo para crear / editar nota (mediante archivo .ui de Qt Creator)
// ─────────────────────────────────────────────────────────────
bool NotasWidget::dialogoNota(QString &titulo, QString &descripcion,
                              QString &fechaLimite, QString &prioridad,
                              int idEdicion) {
  DialogNuevaNota dlg(this, idEdicion >= 0);
  dlg.setDatos(titulo, descripcion, fechaLimite, prioridad);

  if (dlg.exec() != QDialog::Accepted) {
    return false;
  }

  titulo = dlg.titulo();
  descripcion = dlg.descripcion();
  prioridad = dlg.prioridad();
  fechaLimite = dlg.fechaLimite();
  return true;
}

// ─────────────────────────────────────────────────────────────
// Slots
// ─────────────────────────────────────────────────────────────
void NotasWidget::onNuevaNota() {
  QString titulo, descripcion, fechaLimite, prioridad = "Normal";
  if (!dialogoNota(titulo, descripcion, fechaLimite, prioridad))
    return;

  QString usuario = conf->getUsuario();
  if (!base.crearNota(conexionDB, titulo, descripcion, usuario, fechaLimite,
                      prioridad)) {
    QMessageBox::critical(this, tr("Error"),
                          tr("No se ha podido guardar la nota."));
    return;
  }
  refrescar();
}

void NotasWidget::onFiltroChanged(int /*index*/) { refrescar(); }

void NotasWidget::onDoubleClicked(const QModelIndex &index) {
  Q_UNUSED(index)
  if (conf && conf->permisos() && !conf->permisos()->tiene("notas.modificar"))
    return;

  int id = idNotaSeleccionada();
  if (id < 0)
    return;

  // Recuperar datos actuales de la nota seleccionada (del modelo)
  QModelIndex srcIdx = proxyModel->mapToSource(tablaView->currentIndex());
  int row = srcIdx.row();

  QString prioridad = modelo->data(modelo->index(row, 1)).toString();
  QString titulo = modelo->data(modelo->index(row, 2)).toString();
  QString fechaLimite = modelo->data(modelo->index(row, 5)).toString();
  QString descripcion = modelo->data(modelo->index(row, 7)).toString();

  if (!dialogoNota(titulo, descripcion, fechaLimite, prioridad, id))
    return;

  if (!base.editarNota(conexionDB, id, titulo, descripcion, fechaLimite,
                       prioridad)) {
    QMessageBox::critical(this, tr("Error"),
                          tr("No se ha podido actualizar la nota."));
    return;
  }
  refrescar();
}

void NotasWidget::onContextMenu(const QPoint &pos) {
  QModelIndex idx = tablaView->indexAt(pos);
  if (!idx.isValid())
    return;

  QModelIndex srcIdx = proxyModel->mapToSource(idx);
  QString estadoActual =
      modelo->data(modelo->index(srcIdx.row(), 6)).toString();
  QString prioActual = modelo->data(modelo->index(srcIdx.row(), 1)).toString();

  QMenu menu(this);
  bool canModificar = (conf && conf->permisos() && conf->permisos()->tiene("notas.modificar"));
  bool canBorrar = (conf && conf->permisos() && conf->permisos()->tiene("notas.borrar"));

  // Estado
  if (canModificar) {
    if (estadoActual != "Completada") {
      QAction *acComp = menu.addAction(tr("✅  Marcar como completada"));
      connect(acComp, &QAction::triggered, this,
              &NotasWidget::onMarcarCompletada);
    } else {
      QAction *acPend = menu.addAction(tr("🔄  Marcar como pendiente"));
      connect(acPend, &QAction::triggered, this, &NotasWidget::onMarcarPendiente);
    }
    menu.addSeparator();

    // Prioridad
    QMenu *menuPrio = menu.addMenu(tr("🏷  Cambiar prioridad"));
    for (const QString &p : {tr("Alta"), tr("Normal"), tr("Baja")}) {
      QAction *ac = menuPrio->addAction((p == prioActual ? "● " : "○ ") + p);
      QString pFinal = p;
      connect(ac, &QAction::triggered, this,
              [this, pFinal]() { onCambiarPrioridad(pFinal); });
    }
    menu.addSeparator();

    QAction *acEditar = menu.addAction(tr("✏  Editar nota"));
    connect(acEditar, &QAction::triggered, this,
            [this, idx]() { onDoubleClicked(idx); });
  }

  if (canBorrar) {
    QAction *acBorrar = menu.addAction(tr("🗑  Eliminar nota"));
    connect(acBorrar, &QAction::triggered, this, &NotasWidget::onEliminar);
  }

  menu.exec(tablaView->viewport()->mapToGlobal(pos));
}

void NotasWidget::onMarcarCompletada() {
  int id = idNotaSeleccionada();
  if (id < 0)
    return;
  base.actualizarEstadoNota(conexionDB, id, "Completada");
  refrescar();
}

void NotasWidget::onMarcarPendiente() {
  int id = idNotaSeleccionada();
  if (id < 0)
    return;
  base.actualizarEstadoNota(conexionDB, id, "Pendiente");
  refrescar();
}

void NotasWidget::onEliminar() {
  int id = idNotaSeleccionada();
  if (id < 0)
    return;
  int resp = QMessageBox::question(
      this, tr("Eliminar nota"),
      tr("¿Seguro que quieres eliminar esta nota?\nEsta acción no se puede "
         "deshacer."),
      QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
  if (resp != QMessageBox::Yes)
    return;
  base.eliminarNota(conexionDB, id);
  refrescar();
}

void NotasWidget::onCambiarPrioridad(const QString &prioridad) {
  int id = idNotaSeleccionada();
  if (id < 0)
    return;
  base.actualizarPrioridadNota(conexionDB, id, prioridad);
  refrescar();
}

#include <QStyleOption>
void NotasWidget::paintEvent(QPaintEvent *) {
  QStyleOption opt;
  opt.initFrom(this);
  QPainter p(this);
  style()->drawPrimitive(QStyle::PE_Widget, &opt, &p, this);
}

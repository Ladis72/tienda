#include "dialogcambiocodigo.h"
#include "buscarproducto.h"
#include "syncmanager.h"
#include "ui_dialogcambiocodigo.h"
#include <QMessageBox>

extern Configuracion *conf;

DialogCambioCodigo::DialogCambioCodigo(const QString &codActual,
                                       const QString &descripcion,
                                       const QStringList &tiendas,
                                       QWidget *parent)
    : QDialog(parent), ui(new Ui::DialogCambioCodigo) {
  ui->setupUi(this);
  ui->labelInfo->setText("Código actual: " + codActual);
  ui->labelArticulo->setText(descripcion);

  // Llenar combo de fuentes
  ui->comboBoxFuente->addItem("NUBE");
  if (!tiendas.isEmpty()) {
    ui->comboBoxFuente->addItems(tiendas);
  }
}

DialogCambioCodigo::~DialogCambioCodigo() { delete ui; }

QString DialogCambioCodigo::getNuevoCodigo() const {
  return ui->lineEditNuevoCodigo->text().trimmed();
}

void DialogCambioCodigo::on_pushButtonBuscarNube_clicked() {
  QString fuente = ui->comboBoxFuente->currentText();
  QString conName = fuente;

  if (fuente == "NUBE") {
    if (!QSqlDatabase::database(SyncManager::CONEXION_NUBE).isOpen()) {
      conName = conf ? conf->getConexionMaster() : "DB";
    } else {
      conName = SyncManager::CONEXION_NUBE;
    }
  }

  if (!QSqlDatabase::database(conName).isOpen()) {
    QMessageBox::warning(this, "Aviso",
                         QString("No se pudo conectar con: %1").arg(fuente));
    return;
  }

  // Usar la búsqueda de producto en la fuente seleccionada
  QSqlQuery consulta =
      base.buscarProducto(QSqlDatabase::database(conName), "articulos", "");
  BuscarProducto *buscar = new BuscarProducto(this, consulta);
  if (buscar->exec() == QDialog::Accepted) {
    ui->lineEditNuevoCodigo->setText(buscar->resultado);
  }
  delete buscar;
}

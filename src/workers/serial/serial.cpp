#include "radapter/radapter.hpp"
#include "builtin.hpp"
#include "workers/binary_worker.hpp"
#include <QSerialPort>
#include <QSerialPortInfo>

using SerialParity = QSerialPort::Parity;

RAD_DESCRIBE(SerialParity) {
	MEMBER("no", _::NoParity);
	MEMBER("even", _::EvenParity);
	MEMBER("odd", _::OddParity);
	MEMBER("space", _::SpaceParity);
	MEMBER("mark", _::MarkParity);
}


using SerialStopBits = QSerialPort::StopBits;

RAD_DESCRIBE(SerialStopBits) {
	MEMBER("1", _::OneStop);
	MEMBER("1.5", _::OneAndHalfStop);
	MEMBER("2", _::TwoStop);
}

using SerialFlowControl = QSerialPort::FlowControl;

RAD_DESCRIBE(SerialFlowControl) {
	MEMBER("no", _::NoFlowControl);
	MEMBER("hardware", _::HardwareControl);
	MEMBER("software", _::SoftwareControl);
}

using SerialOpenMode = QIODevice::OpenModeFlag;

RAD_DESCRIBE(SerialOpenMode) {
	MEMBER("read", _::ReadOnly);
	MEMBER("r", _::ReadOnly);
	MEMBER("write", _::WriteOnly);
	MEMBER("w", _::WriteOnly);
	MEMBER("read_write", _::ReadWrite);
	MEMBER("rw", _::ReadWrite);
}

namespace radapter::serial
{

struct SerialConfig : BinaryConfig
{
	string port;
	uint32_t baud;

	WithDefault<uint16_t> data_bits = uint16_t(8);
	WithDefault<SerialParity> parity = SerialParity::NoParity;
	WithDefault<SerialStopBits> stop_bits = SerialStopBits::OneStop;
	WithDefault<SerialFlowControl> flow_control = SerialFlowControl::NoFlowControl;
	WithDefault<SerialOpenMode> open_mode = SerialOpenMode::ReadWrite;
};

RAD_DESCRIBE(SerialConfig) {
	PARENT(BinaryConfig);
	RAD_MEMBER(port);
	RAD_MEMBER(baud);
	RAD_MEMBER(data_bits);
	RAD_MEMBER(parity);
	RAD_MEMBER(stop_bits);
	RAD_MEMBER(flow_control);
	RAD_MEMBER(open_mode);
}

class SerialWorker final : public BinaryWorker
{
	Q_OBJECT
private:
	SerialConfig config;
	QSerialPort* port;
	vector<uint8_t> buffer;
public:
	SerialWorker(SerialConfig conf, Instance* inst) :
		BinaryWorker(EnsureName(conf, conf.port), inst, "serial")
	{
		config = std::move(conf);
		port = new QSerialPort(QString::fromStdString(config.port), this);
        port->setBaudRate(int(config.baud));
		port->setDataBits(QSerialPort::DataBits(config.data_bits.value));
		port->setParity(config.parity);
		port->setStopBits(config.stop_bits);
		port->setFlowControl(config.flow_control);
		if (!port->open(config.open_mode.value)) {
			Raise("Could not open port {}: {}", config.port, port->errorString());
		}
		connect(port, &QSerialPort::readyRead, this, [this]{
			auto chunk = port->readAll();
			buffer.insert(buffer.end(), chunk.begin(), chunk.end());
			ReceiveBinary(buffer);
		});
	}

	void SendBinary(string_view buff) override {
        port->write(buff.data(), qint64(buff.size()));
		port->flush();
	}
};

}

namespace radapter::builtin::workers
{

void serial(Instance* inst) {
	using namespace radapter::serial;
	inst->RegisterWorker<SerialWorker>("Serial");
	inst->RegisterSchema<SerialConfig>("Serial");

}

}

#include "serial.moc"
